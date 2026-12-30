/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ASSEMBLYRULES_H
#define _PLAYERBOT_ASSEMBLYRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "GroupPurposeRules.h"
#include "PlannerIndexes.h"
#include "SeatFit.h"

// A bot recruits members for a purpose (groups and guilds WS12a, plan section 3.5). Game-free rules over plain data,
// for the world thread's assembly manager (WS12b), which passes the time in; assembly-rules-selftest.cpp compiles it.
//
// - A request is a purpose in Assembling: open slots beside the asker (a role and a level band each), the steps it
//   may use and a deadline. The steps run in a fixed order (friends, guild, earshot, zone, city); each offers the open
//   slots to its candidates, waits its time and takes the best fits among the takes; slots still open go to the next
//   step, and no step left ends the request Failed at its last step.
// - A round is the search from the request's first step. A bot is offered once per round; a member that cannot come
//   leaves for good and its slot starts a new round, back in Assembling, while the deadline allows.
// - Every call at or after the deadline ends a live request (Deadline); NextCheck never lies beyond it, so a manager
//   that looks only at the requests whose time has come ends each by its deadline.
// - The asker remembers a Failed or Deadline end (kind and target) and does not ask again inside the memory.
namespace AssemblyRules
{
using GroupPurposeRules::EndReason;
using GroupPurposeRules::Kind;
using GroupPurposeRules::State;
using FriendList = std::vector<std::pair<uint32_t, uint32_t>>;  // FriendView::Of: (partner, score), strongest first

enum class Role : uint8_t
{
    Any = 0,
    Tank = 1,
    Healer = 2,
    Damage = 3
};
constexpr std::array<std::string_view, 4> ROLE_WORDS = {"any", "tank", "healer", "damage"};
constexpr std::string_view ROLE_LETTERS = "athd";  // the needs text's

// Stored as the purpose's step: 0 is none, so failed:<step> always names a step. The order is the search's
enum class Step : uint8_t
{
    None = 0,
    Friends = 1,  // a whisper reaches any online friend
    Guild = 2,    // guild chat reaches every online member
    Earshot = 3,  // a shout: the bots within yell range of the asker
    Zone = 4,     // the who-list of the asker's zone
    City = 5,     // the asker walks to its capital, then earshot and zone there
    Who = 6       // the last call: the whole who-list, only where bots are scarce (ScarceCount)
};
constexpr std::array<std::string_view, 7> STEP_WORDS = {"", "friends", "guild", "earshot", "zone", "city", "who"};
constexpr uint8_t LAST_STEP = 6;
constexpr uint8_t STEP_MASK = 0x7E;  // the bits of Friends to Who

// The needs column is VARCHAR(255); the longest request (every step, every slot filled, 3-digit levels, 10-digit
// guids) must fit
constexpr size_t NEEDS_LENGTH = 255;
constexpr size_t MAX_SLOTS = 12;
constexpr size_t LONGEST_NEEDS = LAST_STEP + 1 + MAX_SLOTS * (1 + 3 + 1 + 3 + 1 + 10) + (MAX_SLOTS - 1);
static_assert(LONGEST_NEEDS <= NEEDS_LENGTH, "the longest request must fit the needs column");

// The meeting radius (groups and guilds WS12d): a bot within so many yards (3D) of the meeting place stands there
constexpr float MEET_YARDS = 15.0f;
// A Gathering request is looked at so often (seconds): who stands at the meeting place now
constexpr uint32_t GATHER_LOOK_SECONDS = 2;
// A take whose join a passing hindrance holds up (LookAtJoin) keeps its slot at most so long, looked at so often
// (seconds)
constexpr uint32_t JOIN_WAIT_SECONDS = 30;
constexpr uint32_t JOIN_LOOK_SECONDS = 1;

inline bool AtMeeting(float dx, float dy, float dz)
{
    return std::isfinite(dx) && std::isfinite(dy) && std::isfinite(dz) &&
           dx * dx + dy * dy + dz * dz <= MEET_YARDS * MEET_YARDS;
}

// The step city (WS12e): of the ways to the side's capitals (seconds by the route; negative: none), the shortest's
// index, the first on a tie; none when no capital can be reached
inline std::optional<size_t> NearestCity(std::vector<float> const& seconds)
{
    std::optional<size_t> nearest;
    for (size_t index = 0; index < seconds.size(); ++index)
        if (std::isfinite(seconds[index]) && seconds[index] >= 0.0f && (!nearest || seconds[index] < seconds[*nearest]))
            nearest = index;
    return nearest;
}

// SharedDefines' class ids
constexpr uint8_t CLASS_WARRIOR = 1;
constexpr uint8_t CLASS_PALADIN = 2;
constexpr uint8_t CLASS_PRIEST = 5;
constexpr uint8_t CLASS_DEATH_KNIGHT = 6;
constexpr uint8_t CLASS_SHAMAN = 7;
constexpr uint8_t CLASS_DRUID = 11;

// A role mask: a bit per role (RoleBit; Any has none). A bot's spec fills one role (PlayerbotAI::IsTank, IsHeal, IsDps
// by spec), a class may fill several (ClassRoles)
constexpr uint8_t RoleBit(Role role) { return static_cast<uint8_t>(1u << static_cast<uint8_t>(role)); }
constexpr uint8_t SPEC_ROLES = RoleBit(Role::Tank) | RoleBit(Role::Healer) | RoleBit(Role::Damage);

struct Tuning
{
    // Per step (index Step): how long it waits for answers. City's starts when the asker stands in the capital; its
    // walk there is bounded by the request's deadline
    std::array<uint32_t, LAST_STEP + 1> stepSeconds = {0, 20, 20, 15, 20, 600, 20};
    // Dungeons-4 WJ30: the step `who` opens while an open slot's role has fewer bots that fit it on the server
    uint32_t scarceBots = 8;
    uint32_t friendScore = 60;                // FriendRules' threshold
    float yellRange = 300.0f;                 // the core's ListenRange.Yell
    uint32_t memorySeconds = 1800;            // a failed request is not asked again for so long
    Planner::QuestGroupRules::FitTuning fit;  // WS17d: the seating's fit points (Playerbots.QuestGroup.Fit*)
    // Groups-2 GR19b: a request whose last step is over waits so long after its latest offer to a person for that
    // person's yes (take_seat) before it fails; a person reads and answers slower than a planner
    uint32_t personSeconds = 60;
    // PvE development WPE31: a gathering raid waits so long for the members that are not there (RaidWaves.h)
    uint32_t raidGatherSeconds = 1800;
};

struct Slot
{
    Role role = Role::Any;
    uint8_t minLevel = 1;
    uint8_t maxLevel = 1;
    uint32_t member = 0;      // 0: open
    uint8_t memberClass = 0;  // as the member gave them in its take; 0 after a reload
    uint8_t memberLevel = 0;
    uint8_t memberSpec = 0;  // the main talent tab plus one, with its class: the fit's seat; 0 after a reload
    bool memberHeals = false;
    int memberFit = 0;     // its fit points when it was seated, for the row
    bool arrived = false;  // at the meeting place
    // Until when its member's join waits for a passing hindrance to end (LookAtJoin); 0: it is in the group. Not saved
    uint32_t joinUntil = 0;
};

inline bool Joining(Slot const& slot) { return slot.member && slot.joinUntil; }

// A candidate the current step may offer to
struct Offer
{
    uint32_t guid = 0;
    uint32_t friendship = 0;  // the asker's friend score with it, 0 below the friend score
    bool person = false;      // GR19a: a person (WhoEntry::person), offered once per request and never asked an Answer
};

// A candidate's answer through its own planner; it names the serial its offer carried
struct Answer
{
    uint32_t guid = 0;
    uint32_t serial = 0;
    bool take = false;
    uint8_t classId = 0;
    uint8_t level = 0;
    float way = 0.0f;   // the caller's measure of its way to the meeting place: shorter is better
    uint8_t roles = 0;  // the roles its spec fills (RoleBit): a take fills only a slot of one of them
    uint8_t spec = 0;   // WS17d: its main talent tab plus one (0: unknown) and whether it heals: the fit's seat
    bool heals = false;
};

struct Offered
{
    uint32_t friendship = 0;
    bool answered = false;
    bool take = false;
    uint8_t classId = 0;
    uint8_t level = 0;
    float way = 0.0f;
    uint8_t roles = 0;
    uint8_t spec = 0;
    bool heals = false;
};

// PvE development WPE31: a raid's seats by role, from its catalogue row (RaidSeatsOf, RaidWaves.h)
struct RaidSeats
{
    uint8_t size = 0;
    uint8_t least = 0;  // the least number it goes with
    uint8_t tanksMin = 0;
    uint8_t tanksMax = 0;
    uint8_t healersMin = 0;
    uint8_t healersMax = 0;
    uint8_t minLevel = 1;
    uint8_t maxLevel = 1;
};

struct RaidMember
{
    uint32_t guid = 0;
    Role role = Role::Damage;
};

// A raid request's own state beside its current wave (Request::slots). Not saved: after a restart the manager gives
// the seats and the members again (from the catalogue and the group), the rest starts anew
struct RaidState
{
    RaidSeats seats;
    std::vector<RaidMember> aboard;  // the asker and the members of the earlier waves; while Gathering every member
    uint8_t dry = 0;                 // the roles (RoleBit) a whole search left open: not asked for again
    bool waveOver = false;           // the wave is full or its last step is over: NextWave decides
    bool replaced = false;           // the one search for replacements is spent
    uint32_t gathered = 0;           // the members it began to gather with
    uint32_t gatherEnds = 0;         // when who is not there is left out; 0: not set
};

struct Request
{
    uint32_t asker = 0;
    Kind kind = Kind::Meet;
    uint32_t target = 0;
    std::vector<Slot> slots;
    uint8_t steps = 0;      // a bit per Step (StepBit)
    uint32_t deadline = 0;  // absolute seconds, the purpose's

    State state = State::Assembling;
    EndReason reason = EndReason::None;
    Step step = Step::None;  // the current one; after a Failed end the last one
    uint32_t serial = 0;     // counts the step starts
    uint32_t stepEnds = 0;
    bool offersMade = false;  // the step's offers are out (a city step's after the walk)
    bool held = false;        // the step's offers waited for the asker to be seen: its time starts with them
    bool askerArrived = false;
    std::unordered_map<uint32_t, Offered> offered;  // in this step
    std::unordered_set<uint32_t> asked;             // in this round
    std::vector<uint32_t> lost;                     // could not come: never offered this request again
    // Groups-2 GR19a: the persons offered a seat in this request, each once (a new round keeps them). No planner
    // answers for a person, so it is in neither offered nor asked: no step waits for it, and its yes is TakeSeat
    std::unordered_set<uint32_t> persons;
    bool guildAsked = false;  // WGU6e: the request's one guild line is said; not saved, as persons
    // Planner PX2d: the city step's capitals worth the walk (CitiesWorth), unset until looked; not saved
    std::optional<uint8_t> cities;
    uint32_t personUntil = 0;  // GR19b: until when the request waits for a person's yes at its last step (PersonsAsked)
    // An elite request's figures for its candidates' worth (WS3b): the asker's worth of the target in value units and
    // its work in minutes; not saved, so 0 after a restart (then only a test's joins takes)
    float worth = 0.0f;
    float workMinutes = 0.0f;
    uint32_t crew = 0;  // the asker's test crew when it asked (PlayerbotAI::testCrew); not saved
    // WS17d: who is in the party before the slots (the asker and its group), for the fit; not saved, so empty after a
    // restart (then the seated members only)
    std::vector<Planner::QuestGroupRules::Seat> party;
    RaidState raid;  // Kind::Raid only
    // The only bots and persons that may be offered (a guild meeting's party); empty: everyone the step reaches. Not
    // saved, so a request resumed after a restart offers as one without a list. A raid's holds for its first
    // waves (WPE32, RaidWaves.h), which ask no farther than the guild step
    std::vector<uint32_t> only;
};

// A kind whose request asks for its seats wave after wave into one group (WPE31): a wave that is over does not end or
// gather it, and it gathers by RaidWaves.h
inline bool InWaves(Kind kind) { return kind == Kind::Raid; }

inline std::string_view RoleWord(Role role)
{
    return GroupPurposeRules::WordOf(ROLE_WORDS, static_cast<uint8_t>(role));
}

// What a dungeon's ask names: "<dungeon>, as <role>", without a role for an any seat (an empty word) or in guild chat;
// empty for an unknown dungeon
inline std::string DungeonAskDetail(std::string_view dungeon, std::string_view role, bool guild)
{
    std::string detail(dungeon);
    if (detail.empty() || role.empty() || guild)
        return detail;
    return detail.append(", as ").append(role);
}

inline std::string_view StepWord(Step step)
{
    return GroupPurposeRules::WordOf(STEP_WORDS, static_cast<uint8_t>(step));
}

inline std::optional<Role> ParseRole(std::string_view word)
{
    return GroupPurposeRules::ParseWord<Role>(ROLE_WORDS, word);
}

inline std::optional<Step> ParseStep(std::string_view word)
{
    return GroupPurposeRules::ParseWord<Step>(STEP_WORDS, word);
}

inline uint8_t StepBit(Step step) { return static_cast<uint8_t>(1u << static_cast<uint8_t>(step)); }

inline Step NextStep(uint8_t steps, Step after)
{
    for (uint8_t step = static_cast<uint8_t>(after) + 1; step <= LAST_STEP; ++step)
        if (steps & StepBit(static_cast<Step>(step)))
            return static_cast<Step>(step);

    return Step::None;
}

inline Step FirstStep(uint8_t steps) { return NextStep(steps, Step::None); }

// The roles a class can fill, as LfgActions assigns them. Only the fallback for a who entry without its spec's role
// (WhoEntry::roles == 0); a take gives its spec's role (Answer::roles), and the slots are matched by that
inline uint8_t ClassRoles(uint8_t classId)
{
    if (!classId || classId == 10 || classId > CLASS_DRUID)
        return 0;

    uint8_t roles = RoleBit(Role::Damage);
    if (classId == CLASS_WARRIOR || classId == CLASS_PALADIN || classId == CLASS_DEATH_KNIGHT || classId == CLASS_DRUID)
        roles |= RoleBit(Role::Tank);
    if (classId == CLASS_PALADIN || classId == CLASS_PRIEST || classId == CLASS_SHAMAN || classId == CLASS_DRUID)
        roles |= RoleBit(Role::Healer);
    return roles;
}

// Any takes a bot that fills any role
inline bool RolesFit(Role role, uint8_t roles)
{
    return role == Role::Any ? (roles & SPEC_ROLES) != 0 : (roles & RoleBit(role)) != 0;
}

inline bool ClassFits(Role role, uint8_t classId) { return RolesFit(role, ClassRoles(classId)); }

// The roles a who entry is offered a seat by: the one its spec fills, else (unknown) what its class can fill
inline uint8_t OfferedRoles(Planner::WhoEntry const& entry)
{
    return entry.roles ? entry.roles : ClassRoles(entry.classId);
}

inline bool SlotTakes(Slot const& slot, uint8_t roles, uint8_t level)
{
    return RolesFit(slot.role, roles) && level >= slot.minLevel && level <= slot.maxLevel;
}

inline bool OpenSlotTakes(Request const& request, uint8_t roles, uint8_t level)
{
    return std::any_of(request.slots.begin(), request.slots.end(),
                       [&](Slot const& slot) { return !slot.member && SlotTakes(slot, roles, level); });
}

inline size_t OpenSlots(Request const& request)
{
    return static_cast<size_t>(
        std::count_if(request.slots.begin(), request.slots.end(), [](Slot const& slot) { return !slot.member; }));
}

inline bool IsMember(Request const& request, uint32_t guid)
{
    return guid && (std::any_of(request.slots.begin(), request.slots.end(),
                                [guid](Slot const& slot) { return slot.member == guid; }) ||
                    std::any_of(request.raid.aboard.begin(), request.raid.aboard.end(),
                                [guid](RaidMember const& member) { return member.guid == guid; }));
}

inline bool Live(Request const& request)
{
    return request.state == State::Assembling || request.state == State::Gathering;
}

// On the request's list if it has one, not the asker, a member, one offered in this round (a person: in this request)
// or one that could not come
inline bool Offerable(Request const& request, uint32_t guid)
{
    return request.state == State::Assembling && guid && guid != request.asker && !IsMember(request, guid) &&
           !request.asked.count(guid) && !request.persons.count(guid) &&
           std::find(request.lost.begin(), request.lost.end(), guid) == request.lost.end() &&
           (request.only.empty() || std::find(request.only.begin(), request.only.end(), guid) != request.only.end());
}

// Groups-2 GR19a (GR.12): the kinds whose requests may offer a seat to a person. An elite quest's party and a
// dungeon's (groups-3 GC11, GC.4) may take one (GR19b asks); not a meet, a questing group or a company
inline bool OffersPersons(Kind kind) { return kind == Kind::EliteQuest || kind == Kind::Dungeon; }

// The index of the open slot the roles and level are seated in, a slot of its own role before an any slot; the
// slots' size when none takes it
inline size_t SeatFor(Request const& request, uint8_t roles, uint8_t level)
{
    size_t seat = request.slots.size();
    for (size_t index = 0; index < request.slots.size(); ++index)
    {
        Slot const& slot = request.slots[index];
        if (!slot.member && SlotTakes(slot, roles, level) &&
            (seat == request.slots.size() || (request.slots[seat].role == Role::Any && slot.role != Role::Any)))
            seat = index;
    }
    return seat;
}

// Empty when the request may begin, else what is wrong
inline std::string Validate(Request const& request, uint32_t now)
{
    if (!request.asker)
        return "no asker";
    if (request.slots.empty() || request.slots.size() > MAX_SLOTS)
        return "1 to " + std::to_string(MAX_SLOTS) + " slots";
    for (Slot const& slot : request.slots)
        if (static_cast<uint8_t>(slot.role) >= ROLE_WORDS.size() || !slot.minLevel || slot.minLevel > slot.maxLevel ||
            slot.member)
            return "each slot an open role with a level band low-high";
    if (!(request.steps & STEP_MASK) || (request.steps & ~STEP_MASK))
        return "at least one step of friends, guild, earshot, zone, city, who";
    if (request.deadline <= now)
        return "the deadline must lie after now";
    if (InWaves(request.kind) && !request.raid.seats.size)
        return "a raid needs its catalogue row's seats";

    return "";
}

// Dungeons-2 WE5: a party that never got in failed too; WPE31: a raid that lost too many while it gathered
inline bool CountsAsFailed(EndReason reason)
{
    return reason == EndReason::Failed || reason == EndReason::Deadline || reason == EndReason::NeverIn ||
           reason == EndReason::LostMember;
}

// Dungeons-4 WJ2: whether a dungeon's party ended without ever starting its run, at the step its purpose had reached
// (all in with every start refused counts, WJ23b). At its
// deadline a party some of whose bots stand inside is not one
inline bool NeverGotIn(Kind kind, EndReason reason, uint8_t step, bool botInside)
{
    return kind == Kind::Dungeon && CountsAsFailed(reason) && step <= GroupPurposeRules::ALL_IN_STEP &&
           !(reason == EndReason::Deadline && botInside);
}

// Per asker, kind and target: until when a new request is refused. Plain memory (not kept over a restart); Prune
// drops what has expired
class FailedMemory
{
public:
    // The manager tells it every end; only a failed one counts
    void Remember(Request const& ended, uint32_t now, Tuning const& tuning)
    {
        if (ended.state == State::Ended && CountsAsFailed(ended.reason))
            Remember(ended.asker, ended.kind, ended.target, now, tuning);
    }

    // A failed ask whose request the desk no longer holds (NeverGotIn)
    void Remember(uint32_t asker, Kind kind, uint32_t target, uint32_t now, Tuning const& tuning)
    {
        uint32_t& expiry = _expiry[KeyOf(asker, kind, target)];
        expiry = std::max(expiry, now + tuning.memorySeconds);
    }

    bool Blocks(uint32_t asker, Kind kind, uint32_t target, uint32_t now) const
    {
        auto const it = _expiry.find(KeyOf(asker, kind, target));
        return it != _expiry.end() && it->second > now;
    }

    // Every block of the kind that still holds at now: visit(asker, target, until). The published view of a kind's
    // blocks (dungeons WD5e-ii: the asker's map thread drops a blocked dungeon before it asks)
    template <typename Visit>
    void ForEach(Kind kind, uint32_t now, Visit&& visit) const
    {
        for (auto const& [key, expiry] : _expiry)
            if (std::get<1>(key) == static_cast<uint8_t>(kind) && expiry > now)
                visit(std::get<0>(key), std::get<2>(key), expiry);
    }

    size_t Prune(uint32_t now)
    {
        size_t dropped = 0;
        for (auto it = _expiry.begin(); it != _expiry.end();)
            if (it->second <= now)
            {
                it = _expiry.erase(it);
                ++dropped;
            }
            else
                ++it;

        return dropped;
    }

    size_t Size() const { return _expiry.size(); }

private:
    using Key = std::tuple<uint32_t, uint8_t, uint32_t>;

    static Key KeyOf(uint32_t asker, Kind kind, uint32_t target) { return {asker, static_cast<uint8_t>(kind), target}; }

    std::map<Key, uint32_t> _expiry;
};

inline void StartStep(Request& request, Step step, uint32_t now, Tuning const& tuning)
{
    request.step = step;
    ++request.serial;
    request.stepEnds = std::min(now + tuning.stepSeconds[static_cast<uint8_t>(step)], request.deadline);
    request.offersMade = false;
    request.held = false;
    request.raid.waveOver = false;
    request.offered.clear();
    request.cities.reset();
}

// The step's offers came after a hold (the asker could not be seen): the hold used none of the step's time, which
// starts now. The round's asked bots stay asked
inline void RestartStepTime(Request& request, uint32_t now, Tuning const& tuning)
{
    request.held = false;
    request.stepEnds = std::min(now + tuning.stepSeconds[static_cast<uint8_t>(request.step)], request.deadline);
}

inline void StartRound(Request& request, uint32_t now, Tuning const& tuning)
{
    request.asked.clear();
    StartStep(request, FirstStep(request.steps), now, tuning);
}

// The step is kept only for Failed, as the purpose book keeps it
inline void End(Request& request, EndReason reason)
{
    request.state = State::Ended;
    request.reason = reason;
    if (reason != EndReason::Failed)
        request.step = Step::None;
    request.offersMade = false;
    request.offered.clear();
    request.asked.clear();
    request.persons.clear();
    request.guildAsked = false;
    request.personUntil = 0;
}

inline void Move(Request& request, State to)
{
    if (GroupPurposeRules::IsLegalMove(request.state, to))
        request.state = to;
}

enum class Start : uint8_t
{
    Ok,
    Invalid,        // Validate says why
    RecentlyFailed  // the asker's memory holds a failed request of this kind and target
};

// A new request: Assembling at its first step (the manager then makes the step's offers)
inline Start Begin(Request& request, FailedMemory const& memory, uint32_t now, Tuning const& tuning)
{
    if (!Validate(request, now).empty())
        return Start::Invalid;
    if (memory.Blocks(request.asker, request.kind, request.target, now))
        return Start::RecentlyFailed;

    request.state = State::Assembling;
    request.reason = EndReason::None;
    request.askerArrived = false;
    request.lost.clear();
    StartRound(request, now, tuning);
    return Start::Ok;
}

// Groups-guilds WS20a (WS.77): whether a live purpose holds its members against an offer. Every purpose does but a
// questing group that plays (Questing at Ready): its member is offered a seat like a lone bot, and its take leaves the
// group. A questing group that asks for itself (its purpose reopened as an elite request, not at Ready) holds them
inline bool PurposeHolds(Kind kind, State state) { return kind != Kind::Questing || state != State::Ready; }

// The `held` of a step's offers. `fresh` is the look at the bot itself now (PurposeHolds of the purpose its own group
// or it has), which decides alone: a bot that just left a group is askable at once, whatever the who list still says.
// No look (the bot is not to be found) holds it: it could not answer
inline bool HeldAtOffer(std::optional<bool> fresh) { return fresh.value_or(true); }

// Within a shout of the asker: the same map and instance, within the yell range (3D)
inline bool InEarshot(Planner::WhoEntry const& asker, Planner::WhoEntry const& entry, Tuning const& tuning)
{
    float const range = tuning.yellRange * tuning.yellRange;
    float const dx = entry.x - asker.x;
    float const dy = entry.y - asker.y;
    float const dz = entry.z - asker.z;
    return entry.mapId == asker.mapId && entry.instanceId == asker.instanceId && dx * dx + dy * dy + dz * dz <= range;
}

// Groups-2 GR19a: whether the step reaches a person, by the bots' rules: a whisper to one the asker knows at the
// friend score (`friendship`, its acquaintance score or 0), a shout, the zone, the city (shout and zone), and the
// guild step the asker's own guild (WGU6e)
inline bool StepReaches(Step step, Planner::WhoEntry const& asker, Planner::WhoEntry const& entry, uint32_t friendship,
                        Tuning const& tuning)
{
    switch (step)
    {
        case Step::Friends:
            return friendship > 0;
        case Step::Earshot:
            return InEarshot(asker, entry, tuning);
        case Step::Zone:
            return entry.zoneId == asker.zoneId;
        case Step::City:
            return InEarshot(asker, entry, tuning) || entry.zoneId == asker.zoneId;
        case Step::Guild:
            return asker.guildId && entry.guildId == asker.guildId;
        case Step::Who:  // dungeons-4 WJ30: never a person
        case Step::None:
            break;
    }
    return false;
}

// Dungeons-4 WJ30: how scarce bots are for the request: over the roles of its open slots, the fewest bots of the
// asker's side that an open slot of the role takes by role and level. The asker is not counted; a bot a purpose holds
// or in a dungeon is
inline uint32_t ScarceCount(Request const& request, Planner::WhoEntry const& asker, Planner::WhoSnapshot const& who)
{
    uint32_t fewest = std::numeric_limits<uint32_t>::max();
    for (Slot const& wanted : request.slots)
    {
        if (wanted.member)
            continue;

        auto const fits = [&](Planner::WhoEntry const& entry)
        {
            return entry.team == asker.team && entry.guid != asker.guid &&
                   std::any_of(request.slots.begin(), request.slots.end(),
                               [&](Slot const& slot)
                               {
                                   return !slot.member && slot.role == wanted.role &&
                                          SlotTakes(slot, OfferedRoles(entry), entry.level);
                               });
        };
        fewest = std::min(fewest, static_cast<uint32_t>(std::count_if(who.entries.begin(), who.entries.end(), fits)));
    }
    return fewest;
}

// The bots the current step may offer to: the asker's side, offerable, not held by a purpose, and fitting an open
// slot by the role its spec fills (OfferedRoles) and level. The step `who` reaches all of them while bots are scarce
// (ScarceCount below Tuning::scarceBots, else nobody) and no person. `held(WhoEntry const&)` says whether a purpose
// holds the entry against an offer (the desk: HeldAtOffer). Guild and earshot read the whole snapshot, once per step
// start. Groups-2 GR19a: then, for a kind that OffersPersons, the persons the step reaches by the same rules, by their
// roles (OfferedRoles), not in a group and not held; `knows(guid)` is the asker's acquaintance score with the person
// (FriendMgr::Knows), its friendship from the friend score. The bots' offers come first and are those without persons
template <typename Held, typename Knows>
std::vector<Offer> Candidates(Request const& request, Planner::WhoEntry const& asker, Planner::WhoSnapshot const& who,
                              FriendList const& friends, Held const& held, Knows const& knows, Tuning const& tuning)
{
    std::vector<Offer> offers;
    if (request.state != State::Assembling)
        return offers;

    std::unordered_map<uint32_t, uint32_t> friendship;
    for (auto const& [partner, score] : friends)
        if (score >= tuning.friendScore)
            friendship.emplace(partner, score);

    std::unordered_set<uint32_t> seen;
    auto const consider = [&](Planner::WhoEntry const& entry)
    {
        if (entry.team != asker.team || !Offerable(request, entry.guid) ||
            !OpenSlotTakes(request, OfferedRoles(entry), entry.level) || held(entry) || !seen.insert(entry.guid).second)
            return;

        auto const it = friendship.find(entry.guid);
        offers.push_back({entry.guid, it == friendship.end() ? 0 : it->second});
    };
    auto const earshot = [&]()
    {
        for (Planner::WhoEntry const& entry : who.entries)
            if (InEarshot(asker, entry, tuning))
                consider(entry);
    };
    auto const zone = [&]()
    {
        for (uint32_t const index : who.InZone(asker.zoneId))
            consider(who.entries[index]);
    };

    switch (request.step)
    {
        case Step::Friends:
            for (auto const& [partner, score] : friends)
                if (score >= tuning.friendScore)
                    if (Planner::WhoEntry const* entry = who.Find(partner))
                        consider(*entry);
            break;
        case Step::Guild:
            if (asker.guildId)
                for (Planner::WhoEntry const& entry : who.entries)
                    if (entry.guildId == asker.guildId)
                        consider(entry);
            break;
        case Step::Earshot:
            earshot();
            break;
        case Step::Zone:
            zone();
            break;
        case Step::City:
            earshot();
            zone();
            break;
        case Step::Who:
            if (ScarceCount(request, asker, who) < tuning.scarceBots)
                for (Planner::WhoEntry const& entry : who.entries)
                    consider(entry);
            break;
        case Step::None:
            break;
    }

    if (!OffersPersons(request.kind) || request.step == Step::Who)
        return offers;
    for (Planner::WhoEntry const& entry : who.persons)
    {
        uint32_t const score = knows(entry.guid);
        uint32_t const friendship = score >= tuning.friendScore ? score : 0;
        if (entry.person && !entry.grouped && entry.team == asker.team && Offerable(request, entry.guid) &&
            !held(entry) && OpenSlotTakes(request, OfferedRoles(entry), entry.level) &&
            StepReaches(request.step, asker, entry, friendship, tuning) && seen.insert(entry.guid).second)
            offers.push_back({entry.guid, friendship, true});
    }
    return offers;
}

// The same without persons known to the asker (a person's friendship 0, the friends step reaches none)
template <typename Held>
std::vector<Offer> Candidates(Request const& request, Planner::WhoEntry const& asker, Planner::WhoSnapshot const& who,
                              FriendList const& friends, Held const& held, Tuning const& tuning)
{
    return Candidates(request, asker, who, friends, held, [](uint32_t) { return uint32_t{0}; }, tuning);
}

// Where a city step's asker stands: a bank spot of a capital of its side, and the spot's zone
struct CitySpot
{
    uint32_t mapId = 0;
    uint32_t zoneId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// Planner PX2d: a bit per spot (the first eight) where the city step, the request's current one, would find somebody
// from there: a bot it would offer a seat, or any person of the asker's side it reaches. No bit: the step is passed
// over
template <typename Held, typename Knows>
uint8_t CitiesWorth(Request const& request, Planner::WhoEntry const& asker, Planner::WhoSnapshot const& who,
                    std::vector<CitySpot> const& spots, Held const& held, Knows const& knows, Tuning const& tuning)
{
    uint8_t worth = 0;
    for (size_t index = 0; index < spots.size() && index < 8; ++index)
    {
        CitySpot const& spot = spots[index];
        Planner::WhoEntry there = asker;
        there.mapId = spot.mapId;
        there.instanceId = 0;
        there.zoneId = spot.zoneId;
        there.x = spot.x;
        there.y = spot.y;
        there.z = spot.z;
        bool const person = std::any_of(
            who.persons.begin(), who.persons.end(), [&](Planner::WhoEntry const& entry)
            { return entry.person && entry.team == asker.team && StepReaches(Step::City, there, entry, 0, tuning); });
        if (person || !Candidates(request, there, who, FriendList{}, held, knows, tuning).empty())
            worth |= static_cast<uint8_t>(1u << index);
    }
    return worth;
}

// False for a bot that may not be offered (in this round already, the asker, a member, lost, or no step open). A
// person's offer is kept in persons only (GR19a)
inline bool RecordOffer(Request& request, Offer const& offer)
{
    if (!Offerable(request, offer.guid))
        return false;
    if (offer.person)
    {
        request.persons.insert(offer.guid);
        return true;
    }

    request.asked.insert(offer.guid);
    request.offered[offer.guid].friendship = offer.friendship;
    return true;
}

// Groups-2 GR19b: the step's offers went to a person too: the request waits for a yes at its last step until
// personSeconds from now, never past its deadline (Advance)
inline void PersonsAsked(Request& request, uint32_t now, Tuning const& tuning)
{
    request.personUntil = std::min(now + tuning.personSeconds, request.deadline);
}

// The step's offers are out: from now, all of them answered ends the step early
inline void OffersMade(Request& request)
{
    if (request.state == State::Assembling)
        request.offersMade = true;
}

// Groups-2 GR19a: a person's yes to its offer (GR19b's take_seat), with what it is (its class, level, the roles its
// talents fill, 0: its class's; its spec and heals for the fit). Valid while the request lives and assembles and a
// seat of its roles is open: the person is seated at once, in a slot of its own role before an any slot. Else the
// request is over (ended, at or after its deadline), the person was never offered it (or is seated), or it is full
enum class SeatTake : uint8_t
{
    Seated,
    Full,
    Over,
    NoOffer
};
constexpr std::array<std::string_view, 4> SEAT_WORDS = {"seated", "full", "over", "no_offer"};

inline std::string_view SeatWord(SeatTake take)
{
    return GroupPurposeRules::WordOf(SEAT_WORDS, static_cast<uint8_t>(take));
}

inline SeatTake TakeSeat(Request& request, Answer const& take, uint32_t now)
{
    if (!Live(request) || now >= request.deadline)
        return SeatTake::Over;
    if (!request.persons.count(take.guid))
        return SeatTake::NoOffer;
    uint8_t const roles = take.roles ? take.roles : ClassRoles(take.classId);
    size_t const index =
        request.state == State::Assembling ? SeatFor(request, roles, take.level) : request.slots.size();
    if (index == request.slots.size())
        return SeatTake::Full;
    Slot* const seat = &request.slots[index];

    seat->member = take.guid;
    seat->memberClass = take.classId;
    seat->memberLevel = take.level;
    seat->memberSpec = take.spec;
    seat->memberHeals = take.heals;
    seat->memberFit = 0;
    seat->arrived = false;
    seat->joinUntil = 0;
    request.persons.erase(take.guid);
    return SeatTake::Seated;
}

enum class Heard : uint8_t
{
    Counted,
    Closed,      // the request is not assembling
    OtherStep,   // the offer was of another step
    NotOffered,  // not offered in this step
    Again,       // the first answer stands
    Late         // after the step's time: counts as declined
};

inline Heard Receive(Request& request, Answer const& answer, uint32_t now)
{
    if (request.state != State::Assembling)
        return Heard::Closed;
    if (answer.serial != request.serial)
        return Heard::OtherStep;

    auto const it = request.offered.find(answer.guid);
    if (it == request.offered.end())
        return Heard::NotOffered;
    if (it->second.answered)
        return Heard::Again;
    if (now >= request.stepEnds || now >= request.deadline)
        return Heard::Late;

    Offered& offered = it->second;
    offered.answered = true;
    offered.take = answer.take;
    offered.classId = answer.classId;
    offered.level = answer.level;
    offered.way = std::isnan(answer.way) ? std::numeric_limits<float>::max() : answer.way;
    offered.roles = answer.roles;
    offered.spec = answer.spec;
    offered.heals = answer.heals;
    return Heard::Counted;
}

struct Taker
{
    uint32_t guid = 0;
    uint32_t friendship = 0;
    float way = 0.0f;
    uint8_t classId = 0;
    uint8_t level = 0;
    uint8_t roles = 0;
    uint8_t spec = 0;
    bool heals = false;
    int fit = 0;  // the points against the party as it stands (MatchTakers sets it before each seat)
};

inline Planner::QuestGroupRules::Seat SeatOfTaker(Taker const& taker)
{
    return {taker.classId, taker.spec, taker.heals};
}

// A friend (friendship above 0) before a stranger, then the better fit (WS.51), then the closer friend, then the
// shorter way, then the lower guid: a total order, so the same takers in any order seat the same party
inline bool Before(Taker const& a, Taker const& b)
{
    if ((a.friendship > 0) != (b.friendship > 0))
        return a.friendship > 0;
    if (a.fit != b.fit)
        return a.fit > b.fit;
    if (a.friendship != b.friendship)
        return a.friendship > b.friendship;
    if (a.way != b.way)
        return a.way < b.way;
    return a.guid < b.guid;
}

// The step's takes that fit an open slot by their spec's roles and level, in the lower guid's order (the order the
// seating ranks them in is MatchTakers', by the party)
inline std::vector<Taker> TakersOf(Request const& request)
{
    std::vector<Taker> takers;
    for (auto const& [guid, offered] : request.offered)
        if (offered.answered && offered.take && OpenSlotTakes(request, offered.roles, offered.level))
            takers.push_back({guid, offered.friendship, offered.way, offered.classId, offered.level, offered.roles,
                              offered.spec, offered.heals, 0});

    std::sort(takers.begin(), takers.end(), [](Taker const& a, Taker const& b) { return a.guid < b.guid; });
    return takers;
}

inline bool Augment(std::vector<Slot> const& slots, std::vector<Taker> const& takers, size_t taker,
                    std::vector<int>& owner, std::vector<bool>& visited)
{
    for (size_t slot = 0; slot < slots.size(); ++slot)
    {
        if (slots[slot].member || visited[slot] || !SlotTakes(slots[slot], takers[taker].roles, takers[taker].level))
            continue;

        visited[slot] = true;
        if (owner[slot] < 0 || Augment(slots, takers, static_cast<size_t>(owner[slot]), owner, visited))
        {
            owner[slot] = static_cast<int>(taker);
            return true;
        }
    }

    return false;
}

// The party as it stands: the asker's party, then the members seated in earlier steps (a seat after a reload has no
// class and counts for nothing)
inline std::vector<Planner::QuestGroupRules::Seat> PartyOf(Request const& request)
{
    std::vector<Planner::QuestGroupRules::Seat> party = request.party;
    for (Slot const& slot : request.slots)
        if (slot.member && slot.memberClass)
            party.push_back({slot.memberClass, slot.memberSpec, slot.memberHeals});
    return party;
}

// The open slots' takers, per slot an index into takers or -1; `fitAt` (when given) gets, per taker, its fit at its
// seat. Seat by seat: the takers are ranked by Before against the party so far (the fit read again after each seat),
// and the first that can be placed, with the ones placed before it all seated (a placed one may change slots), takes
// the next seat. So a bot that fits several roles never strands a role only a later taker can fill, no better taker is
// left out for a worse one, and the role slots decide first: a taker that fills no open slot is never ranked
inline std::vector<int> MatchTakers(Request const& request, std::vector<Taker> const& takers,
                                    Planner::QuestGroupRules::FitTuning const& fit, std::vector<int>* fitAt = nullptr)
{
    std::vector<Slot> const& slots = request.slots;
    std::vector<int> owner(slots.size(), -1);
    size_t const open =
        static_cast<size_t>(std::count_if(slots.begin(), slots.end(), [](Slot const& slot) { return !slot.member; }));
    std::vector<Planner::QuestGroupRules::Seat> party = PartyOf(request);
    std::vector<bool> tried(takers.size(), false);
    if (fitAt)
        fitAt->assign(takers.size(), 0);
    size_t placed = 0;
    while (placed < open)
    {
        std::vector<Taker> ranked;
        std::vector<size_t> index;
        for (size_t taker = 0; taker < takers.size(); ++taker)
            if (!tried[taker])
            {
                ranked.push_back(takers[taker]);
                ranked.back().fit = Planner::QuestGroupRules::Fit(SeatOfTaker(takers[taker]), party, fit);
                index.push_back(taker);
            }
        if (ranked.empty())
            break;

        std::vector<size_t> order(ranked.size());
        for (size_t i = 0; i < order.size(); ++i)
            order[i] = i;
        std::sort(order.begin(), order.end(), [&ranked](size_t a, size_t b) { return Before(ranked[a], ranked[b]); });
        bool seated = false;
        for (size_t at : order)
        {
            size_t const taker = index[at];
            tried[taker] = true;
            std::vector<bool> visited(slots.size(), false);
            if (!Augment(slots, takers, taker, owner, visited))
                continue;

            ++placed;
            party.push_back(SeatOfTaker(takers[taker]));
            if (fitAt)
                (*fitAt)[taker] = ranked[at].fit;
            seated = true;
            break;
        }
        if (!seated)
            break;
    }

    return owner;
}

// The step's time is up, all its offers are answered, or the takes so far fill every open slot
inline bool StepOver(Request const& request, uint32_t now)
{
    if (request.state != State::Assembling)
        return false;
    if (now >= request.stepEnds)
        return true;
    if (!request.offersMade)
        return false;
    if (std::all_of(request.offered.begin(), request.offered.end(),
                    [](auto const& entry) { return entry.second.answered; }))
        return true;

    std::vector<Taker> const takers = TakersOf(request);
    size_t const open = OpenSlots(request);
    if (takers.size() < open)
        return false;

    // How many are seated does not depend on the order they are ranked in (every taker is tried once), so no fit points
    std::vector<int> const owner = MatchTakers(request, takers, {});
    return static_cast<size_t>(std::count_if(owner.begin(), owner.end(), [](int index) { return index >= 0; })) == open;
}

// The members whose join still waits (LookAtJoin), in slot order
inline std::vector<uint32_t> JoiningOf(Request const& request)
{
    std::vector<uint32_t> joining;
    for (Slot const& slot : request.slots)
        if (Joining(slot))
            joining.push_back(slot.member);
    return joining;
}

inline bool AnyJoining(Request const& request)
{
    return std::any_of(request.slots.begin(), request.slots.end(), Joining);
}

// When the manager looks again (a live request); never after the deadline. A Gathering one is looked at every
// GATHER_LOOK_SECONDS for who stands at the meeting place, one with a waiting join every JOIN_LOOK_SECONDS
inline uint32_t NextCheck(Request const& request, uint32_t now)
{
    if (AnyJoining(request))
        return std::min({now + JOIN_LOOK_SECONDS, request.deadline,
                         request.state == State::Assembling ? request.stepEnds : request.deadline});
    if (request.state == State::Assembling)
        return std::min(request.stepEnds, request.deadline);
    if (request.state == State::Gathering)
        return std::min(now + GATHER_LOOK_SECONDS, request.deadline);

    return request.deadline;
}

inline bool AllThere(Request const& request)
{
    return request.askerArrived && std::all_of(request.slots.begin(), request.slots.end(), [](Slot const& slot)
                                               { return slot.member && slot.arrived && !slot.joinUntil; });
}

inline void ReadyIfAllThere(Request& request)
{
    // A raid's slots are its last wave only: GatherRaid judges it
    if (request.state != State::Gathering || InWaves(request.kind) || !AllThere(request))
        return;

    Move(request, State::Ready);
    if (GroupPurposeRules::EndsAtReady(request.kind))
        End(request, EndReason::Done);
}

// A request at Ready whose kind goes on (a dungeon, dungeons WD5c; an elite request as questing, WS3b): assembly's
// part is done and the purpose is the kind's owner's. The desk drops it without an end (Desk::HandOver): no purpose
// end, nothing remembered
inline bool HandsOver(Request const& request)
{
    return request.state == State::Ready && !GroupPurposeRules::EndsAtReady(request.kind);
}

// The `Assembly end` row's amount of a request handed over, beside the purpose end codes 1..5 an ended one gives
constexpr int64_t HANDED_OVER_CODE = 6;

// The id of an `Assembly` row: the row's own id (a step, the slots) with the request's kind above it, so a meet's
// rows keep their ids
inline uint32_t RowId(Kind kind, uint32_t id) { return id + 256 * static_cast<uint32_t>(kind); }

// Groups-2 GR6 (the WSL3g landing's note): the `Assembly asked` row's amount is the seconds to the request's deadline
// (below 65536; more clamps to 65535) plus 65536 times the mask of the open slots' roles (OpenRoleMask: RoleBit of
// each slot no member holds yet: any 1, tank 2, healer 4, damage 8). The amount, not the row id, carries it: the id's
// range decoders (kind by id / 256, the slots by id % 256) stay as they are. A row older than this build reads mask 0
constexpr int64_t ASKED_ROLE_UNIT = 65536;

inline uint8_t OpenRoleMask(std::span<Slot const> slots)
{
    uint8_t mask = 0;
    for (Slot const& slot : slots)
        if (!slot.member)
            mask = static_cast<uint8_t>(mask | RoleBit(slot.role));
    return mask;
}

inline int64_t AskedAmount(int64_t seconds, uint8_t openRoles)
{
    return std::clamp<int64_t>(seconds, 0, ASKED_ROLE_UNIT - 1) + ASKED_ROLE_UNIT * openRoles;
}

constexpr uint8_t AskedRoles(int64_t amount) { return static_cast<uint8_t>((amount / ASKED_ROLE_UNIT) & 0xFF); }
constexpr int64_t AskedSeconds(int64_t amount) { return amount % ASKED_ROLE_UNIT; }

struct Change
{
    std::vector<uint32_t> taken;       // new members: the world thread adds each to the group (none once it ended)
    std::vector<uint32_t> passedOver;  // takes no open slot needed
    bool stepStarted = false;          // the manager makes the new step's offers (a city step's after the walk)
};

// The manager's look at a request whose time has come or whose step is over: the deadline ends it; a step that is
// over takes its best fits, then the request gathers, goes on to its next step, or fails at its last
inline Change Advance(Request& request, uint32_t now, Tuning const& tuning)
{
    Change change;
    if (!Live(request))
        return change;
    if (now >= request.deadline)
    {
        End(request, EndReason::Deadline);
        return change;
    }
    if (!StepOver(request, now))
        return change;

    std::vector<Taker> const takers = TakersOf(request);
    std::vector<int> fitAt;
    std::vector<int> const owner = MatchTakers(request, takers, tuning.fit, &fitAt);
    std::vector<bool> placed(takers.size(), false);
    for (size_t index = 0; index < owner.size(); ++index)
    {
        if (owner[index] < 0)
            continue;

        Taker const& taker = takers[static_cast<size_t>(owner[index])];
        Slot& slot = request.slots[index];
        slot.member = taker.guid;
        slot.memberClass = taker.classId;
        slot.memberLevel = taker.level;
        slot.memberSpec = taker.spec;
        slot.memberHeals = taker.heals;
        slot.memberFit = fitAt[static_cast<size_t>(owner[index])];
        slot.arrived = false;
        slot.joinUntil = 0;
        placed[static_cast<size_t>(owner[index])] = true;
    }
    for (size_t index = 0; index < takers.size(); ++index)
        (placed[index] ? change.taken : change.passedOver).push_back(takers[index].guid);
    request.offered.clear();
    request.offersMade = false;

    // WPE31: a raid's wave is over when it is full or its last step is; NextWave decides how it goes on. WPE32: a
    // listed wave asks only friends and guild, where its list is
    Step const next = NextStep(request.steps, request.step);
    if (InWaves(request.kind) &&
        (!OpenSlots(request) || next == Step::None || (!request.only.empty() && next > Step::Guild)))
    {
        request.raid.waveOver = true;
        return change;
    }

    if (!OpenSlots(request))
    {
        Move(request, State::Gathering);
        ReadyIfAllThere(request);
        return change;
    }

    if (next == Step::None)
    {
        // Groups-2 GR19b: a person's offer is open: the last step waits for its yes (TakeSeat) until personUntil
        if (!request.persons.empty() && now < request.personUntil)
        {
            request.stepEnds = request.personUntil;
            request.offersMade = true;
            return change;
        }
        End(request, EndReason::Failed);
        return change;
    }

    StartStep(request, next, now, tuning);
    change.stepStarted = true;
    return change;
}

// The asker or a member is at the meeting place; all there at Gathering is Ready (a meet is done there)
inline bool Arrive(Request& request, uint32_t guid, uint32_t now)
{
    if (!Live(request))
        return false;
    if (now >= request.deadline)
    {
        End(request, EndReason::Deadline);
        return false;
    }

    if (guid && guid == request.asker)
        request.askerArrived = true;
    else
    {
        auto const slot = std::find_if(request.slots.begin(), request.slots.end(),
                                       [guid](Slot const& entry) { return guid && entry.member == guid; });
        if (slot == request.slots.end())
            return false;
        slot->arrived = true;
    }

    ReadyIfAllThere(request);
    return true;
}

// The world thread's look at a Gathering request (WS12d): present holds the asker and the members it found within the
// meeting radius now. The arrivals are counted again from nothing, so one that came and went again does not count;
// all there is Ready (a meet ends Done). True when the request left Gathering that way; false while the party
// gathers, and at or after the deadline, which ends it
inline bool Gather(Request& request, std::vector<uint32_t> const& present, uint32_t now)
{
    if (request.state != State::Gathering)
        return false;
    if (now >= request.deadline)
    {
        End(request, EndReason::Deadline);
        return false;
    }

    request.askerArrived = false;
    for (Slot& slot : request.slots)
        slot.arrived = false;
    for (uint32_t const guid : present)
        Arrive(request, guid, now);
    return request.state != State::Gathering;
}

// A member that cannot come (no way, its trip failed, it died and gave up) leaves; its slot is sought again in a new
// round from the request's first step while the deadline allows. False for a bot that is not a member
inline bool Lose(Request& request, uint32_t guid, uint32_t now, Tuning const& tuning)
{
    if (!Live(request) || !guid)
        return false;

    auto const slot = std::find_if(request.slots.begin(), request.slots.end(),
                                   [guid](Slot const& entry) { return entry.member == guid; });
    if (slot == request.slots.end())
        return false;

    slot->member = 0;
    slot->memberClass = 0;
    slot->memberLevel = 0;
    slot->memberSpec = 0;
    slot->memberHeals = false;
    slot->memberFit = 0;
    slot->arrived = false;
    slot->joinUntil = 0;
    request.lost.push_back(guid);
    if (now >= request.deadline)
    {
        End(request, EndReason::Deadline);
        return true;
    }

    if (request.state == State::Gathering)
        Move(request, State::Assembling);
    StartRound(request, now, tuning);
    return true;
}

// The asker at a join, as the world thread finds it
struct LeadFacts
{
    bool known = false;      // online, and its purpose lives
    bool inWorld = false;    // not between two maps
    bool ownGroup = false;   // in its purpose's group, or alone when the purpose has none
    bool instanced = false;  // in an instance
    bool inTheAir = false;   // on a taxi
};

// The taker at a join
struct TakerFacts
{
    bool person = false;   // by its own yes (TakeSeat): it sits down at once or not at all
    bool known = false;    // online (a bot with its AI)
    bool inWorld = false;  // not between two maps
    bool alive = false;
    bool grouped = false;    // in a group it does not leave for the offer
    bool held = false;       // a purpose holds it
    bool instanced = false;  // in an instance or a battleground queue
    bool otherSide = false;  // of the other faction
    bool inTheAir = false;   // on a taxi
};

// Why a join cannot be made now (empty: it can), and whether that passes by itself in a moment
struct JoinAnswer
{
    std::string_view why;
    bool passing = false;
};

// waited: the join has waited its whole time. A flight then holds it up no more: it is no refusal, only a bad moment
inline JoinAnswer LeadAnswer(LeadFacts const& lead, bool waited)
{
    if (!lead.known)
        return {"the asker is not in the world", false};
    if (!lead.inWorld)
        return {"the asker is between two maps", true};
    if (!lead.ownGroup)
        return {"the asker is in no group of its purpose", false};
    if (lead.instanced)
        return {"the asker is in an instance", false};
    if (lead.inTheAir && !waited)
        return {"the asker is in the air", true};
    return {};
}

inline JoinAnswer TakerAnswer(TakerFacts const& taker, bool waited)
{
    if (!taker.known)
        return {"not in the world", false};
    if (!taker.inWorld)
        return {"between two maps", true};
    if (!taker.alive)
        return {"dead", false};
    if (taker.grouped)
        return {"grouped meanwhile", false};
    if (taker.held)
        return {"a purpose holds it", false};
    if (taker.instanced)
        return {"in an instance or a queue", false};
    if (taker.otherSide)
        return {"another faction", false};
    if (taker.inTheAir && !waited)
        return {"in the air", true};
    return {};
}

enum class JoinStep : uint8_t
{
    Join,  // now, nothing is in its way
    Wait,  // the slot is kept, the next look comes in JOIN_LOOK_SECONDS
    Lose   // for good (Lose)
};

struct JoinLook
{
    JoinStep step = JoinStep::Join;
    std::string_view why;
};

// Dungeons-4 WJ3: one look at a seated taker that is not in the group yet. A passing hindrance of the asker or of the
// taker keeps its slot, for JOIN_WAIT_SECONDS from the first one on; a lasting one, or a passing one after that,
// loses the taker
inline JoinLook LookAtJoin(Slot& slot, LeadFacts const& lead, TakerFacts const& taker, uint32_t now)
{
    bool const waited = taker.person || (slot.joinUntil && now >= slot.joinUntil);
    JoinAnswer answer = LeadAnswer(lead, waited);
    if (answer.why.empty())
        answer = TakerAnswer(taker, waited);
    if (answer.why.empty())
    {
        slot.joinUntil = 0;
        return {};
    }
    if (!answer.passing || waited)
        return {JoinStep::Lose, answer.why};

    if (!slot.joinUntil)
        slot.joinUntil = now + JOIN_WAIT_SECONDS;
    return {JoinStep::Wait, answer.why};
}

inline bool Cancel(Request& request)
{
    if (!Live(request))
        return false;

    End(request, EndReason::Cancelled);
    return true;
}

// After a restart (offers are not saved): an Assembling request starts its current step again in a new round, a
// Gathering one goes on, or seeks again when a slot is open
inline void Resume(Request& request, uint32_t now, Tuning const& tuning)
{
    if (!Live(request))
        return;
    if (now >= request.deadline)
    {
        End(request, EndReason::Deadline);
        return;
    }

    if (request.state == State::Gathering)
    {
        if (OpenSlots(request))
        {
            Move(request, State::Assembling);
            StartRound(request, now, tuning);
        }
        return;
    }

    request.asked.clear();
    StartStep(request, (request.steps & StepBit(request.step)) ? request.step : FirstStep(request.steps), now, tuning);
}

// The needs text (playerbots_group_purpose.needs): the steps' digits in order, a space, then the slots comma
// separated, each <role letter><min>-<max> with :<member> when filled (a member whose join still waits is not in the
// group and not saved: its slot is sought again after a restart): "124 t15-20:4021,h15-20,d15-20". The current
// step is the purpose's step column; arrivals and offers are not saved
inline std::string FormatNeeds(Request const& request)
{
    std::string text;
    for (uint8_t step = 1; step <= LAST_STEP; ++step)
        if (request.steps & StepBit(static_cast<Step>(step)))
            text += static_cast<char>('0' + step);
    text += ' ';
    for (size_t index = 0; index < request.slots.size(); ++index)
    {
        Slot const& slot = request.slots[index];
        if (index)
            text += ',';
        text += ROLE_LETTERS[static_cast<uint8_t>(slot.role) % ROLE_LETTERS.size()];
        text += std::to_string(slot.minLevel) + "-" + std::to_string(slot.maxLevel);
        if (slot.member && !slot.joinUntil)
            text += ":" + std::to_string(slot.member);
    }

    return text;
}

inline bool ParseSlot(std::string_view item, Slot& slot)
{
    if (item.empty())
        return false;
    size_t const role = ROLE_LETTERS.find(item[0]);
    size_t const dash = item.find('-');
    size_t const colon = item.find(':');
    if (role == std::string_view::npos || dash == std::string_view::npos ||
        (colon != std::string_view::npos && colon < dash))
        return false;

    uint32_t minLevel = 0;
    uint32_t maxLevel = 0;
    uint32_t member = 0;
    std::string_view const maxText =
        colon == std::string_view::npos ? item.substr(dash + 1) : item.substr(dash + 1, colon - dash - 1);
    if (!GroupPurposeRules::ParseUint(item.substr(1, dash - 1), minLevel) ||
        !GroupPurposeRules::ParseUint(maxText, maxLevel) || !minLevel || minLevel > maxLevel ||
        maxLevel > std::numeric_limits<uint8_t>::max())
        return false;
    if (colon != std::string_view::npos && (!GroupPurposeRules::ParseUint(item.substr(colon + 1), member) || !member))
        return false;

    slot = Slot{};
    slot.role = static_cast<Role>(role);
    slot.minLevel = static_cast<uint8_t>(minLevel);
    slot.maxLevel = static_cast<uint8_t>(maxLevel);
    slot.member = member;
    return true;
}

// Sets the request's steps and slots; false (the request unchanged) on any fault
inline bool ParseNeeds(std::string_view text, Request& request)
{
    size_t const space = text.find(' ');
    if (!space || space == std::string_view::npos || text.size() > NEEDS_LENGTH)
        return false;

    uint8_t steps = 0;
    uint8_t last = 0;
    for (char const digit : text.substr(0, space))
    {
        if (digit < '1' || digit > '0' + LAST_STEP)
            return false;
        uint8_t const step = static_cast<uint8_t>(digit - '0');
        if (step <= last)
            return false;
        last = step;
        steps |= StepBit(static_cast<Step>(step));
    }

    std::vector<Slot> slots;
    std::string_view rest = text.substr(space + 1);
    while (true)
    {
        size_t const comma = rest.find(',');
        Slot slot;
        if (!ParseSlot(rest.substr(0, comma), slot) || slots.size() == MAX_SLOTS ||
            (slot.member && std::any_of(slots.begin(), slots.end(),
                                        [&slot](Slot const& other) { return other.member == slot.member; })))
            return false;
        slots.push_back(slot);
        if (comma == std::string_view::npos)
            break;
        rest = rest.substr(comma + 1);
    }

    request.steps = steps;
    request.slots = std::move(slots);
    return true;
}
}  // namespace AssemblyRules

#endif
