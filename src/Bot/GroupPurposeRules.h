/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GROUPPURPOSERULES_H
#define _PLAYERBOT_GROUPPURPOSERULES_H

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <vector>

// Why a bot-led group exists and when it ends (groups and guilds WS10, plan section 3.2). Game-free: the kinds, the
// states and their legal moves, the end reasons, and the book of live purposes the world thread's GroupPurposeMgr
// keeps (one per asker, one per group id); the selftest group-purpose-selftest.cpp compiles it.
namespace GroupPurposeRules
{
// Append only: the number is stored (playerbots_group_purpose.kind). Later plans add GuildEvent
enum class Kind : uint8_t
{
    Meet = 0,        // be at a place together; ends when all are there
    Questing = 1,    // quest together (WS13a, plan section 3.9): a party, at Ready at once, no deadline; done at fewer
                     // than two members
    Dungeon = 2,     // a dungeon run (dungeons WD5c): goes on past Ready, its run's end ends it
    EliteQuest = 3,  // recruit what an elite quest lacks (WS3b, section 3.9 point 8): a lone bot's request, or its
                     // questing group's purpose reopened; goes on as Questing at Ready
    Company = 4,     // a person's group with a random bot (groups-2 GR11, CompanyRules): owned by the person, set and
                     // ended by membership; origin (and target) hold its aim, the purpose it replaced
    Objective = 5,   // a party for an outdoor PvP objective that one bot alone cannot take (outdoor-pvp-objectives
                     // WOP22), its target the area's zone; goes on past Ready, the asker's visit ends it
    Raid = 6,        // a raid (PvE development WPE31), its target the catalogue's raid row; seats asked for in waves
                     // (RaidWaves.h); goes on past Ready
};
constexpr std::array<std::string_view, 7> KIND_WORDS = {"meet",    "questing",  "dungeon", "elite",
                                                        "company", "objective", "raid"};

// Stored as the number (playerbots_group_purpose.state)
enum class State : uint8_t
{
    Assembling = 0,  // members are sought (group 0 until a group exists)
    Gathering = 1,   // the party is complete and on its way
    Ready = 2,       // all at the meeting place: the kind's owner takes over (Meet ends here)
    Ended = 3
};
constexpr std::array<std::string_view, 4> STATE_WORDS = {"assembling", "gathering", "ready", "ended"};

// The code is the `Purpose ended` row's amount (with the failed step above it: code + 256 * step)
enum class EndReason : uint8_t
{
    None = 0,
    Done = 1,
    Failed = 2,
    Deadline = 3,
    Cancelled = 4,
    LostMember = 5,
    // Groups and guilds WS20f2 (WS.84): a questing group whose newest plan gives no member on its map an order
    // (QuestGroupRules::NoPlan, NO_PLAN_CAUSE). 6 is no purpose's: the `Assembly end` row's hand-over
    // (AssemblyRules HANDED_OVER_CODE), so its word stays empty
    NoPlan = 7,
    PersonLeft = 8,  // a company's last person left (groups-2 GR11)
    Replaced = 9,    // a purpose a company took over (its aim)
    // Dungeons-2 WE5: a set-out dungeon party not all inside within Playerbots.Assembly.DungeonEntrySeconds
    // (EntryBoundPassed)
    NeverIn = 10,
    // PvE development WPE40: a raid's ends (plan section 3.6)
    Stuck = 11,  // its driver gave up every boss that is left (mod-dungeon-clear's DcWipeRules::OnRaidWipe)
    TooFew = 12  // fewer members left than the least number a raid of its size goes with (RaidEnds)
};
constexpr uint8_t HANDED_OVER_SLOT = 6;  // END_WORDS' empty slot: the hand-over's code, no end reason
constexpr std::array<std::string_view, 13> END_WORDS = {
    "",        "done",        "failed",   "deadline", "cancelled", "lost_member", "",
    "no_plan", "person_left", "replaced", "never_in", "stuck",     "too_few"};

// A console `group purpose` set without seconds; an assembly's default is Playerbots.Assembly.DeadlineSeconds
constexpr uint32_t DEFAULT_DEADLINE_SECONDS = 3600;
constexpr uint32_t MAX_DEADLINE_SECONDS = 7 * 86400;

struct Purpose
{
    uint32_t asker = 0;  // the bot that asked (characters.guid)
    uint32_t group = 0;  // the core's group id, 0 until a group exists
    Kind kind = Kind::Meet;
    uint32_t target = 0;  // the kind's target (assembly's format, 0 in WS10)
    uint32_t map = 0;     // the meeting place
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    State state = State::Assembling;
    uint32_t deadline = 0;  // absolute unix seconds (game time; lab-clock shifts it); 0 only for a kind without one
    EndReason reason = EndReason::None;
    uint8_t step = 0;   // an assembly's current step while live; at a Failed end the failed one (failed:<step>)
    std::string needs;  // an assembly's needs (section 3.5), empty in WS10
    // Dungeons WD26: the kind a reopened purpose came from (ReopensAs): Questing, which it returns to at its end
    // (ReturnsAs), or a Company, which it does not; Meet, stored 0, for a purpose set as it is or back to its first
    // kind. A Company's aim (groups-2 GR11): the kind it replaced, with an elite quest's id in target
    Kind origin = Kind::Meet;
    // Groups-3 GC13: what the person of a dungeon's party said about the run (DungeonCompanyRules::Packed), 0 nothing;
    // it goes with the dungeon
    uint8_t word = 0;
};

template <size_t N>
inline std::string_view WordOf(std::array<std::string_view, N> const& words, uint8_t value)
{
    return value < N ? words[value] : std::string_view("?");
}

inline std::string_view KindWord(Kind kind) { return WordOf(KIND_WORDS, static_cast<uint8_t>(kind)); }
inline std::string_view StateWord(State state) { return WordOf(STATE_WORDS, static_cast<uint8_t>(state)); }
inline std::string_view EndWord(EndReason reason) { return WordOf(END_WORDS, static_cast<uint8_t>(reason)); }

template <typename T, size_t N>
inline std::optional<T> ParseWord(std::array<std::string_view, N> const& words, std::string_view word)
{
    for (size_t i = 0; i < N; ++i)
        if (!words[i].empty() && words[i] == word)
            return static_cast<T>(i);

    return std::nullopt;
}

inline std::optional<Kind> ParseKind(std::string_view word) { return ParseWord<Kind>(KIND_WORDS, word); }
inline std::optional<State> ParseState(std::string_view word) { return ParseWord<State>(STATE_WORDS, word); }
inline bool ValidKind(uint8_t value) { return value < KIND_WORDS.size() && !KIND_WORDS[value].empty(); }

// The legal moves: forward one state, Gathering back to Assembling (a member cannot come, its slot is sought again),
// or to Ended from any live state; Ended has none
inline bool IsLegalMove(State from, State to)
{
    switch (from)
    {
        case State::Assembling:
            return to == State::Gathering || to == State::Ended;
        case State::Gathering:
            return to == State::Ready || to == State::Assembling || to == State::Ended;
        case State::Ready:
            return to == State::Ended;
        case State::Ended:
            return false;
    }

    return false;
}

// The kind's owner takes over at Ready; a Meet is done there
inline bool EndsAtReady(Kind kind) { return kind == Kind::Meet; }
// The kind a purpose goes on as once assembly hands it over at Ready (WS3b): an elite request's party quests on; the
// others keep theirs
inline Kind AfterReady(Kind kind) { return kind == Kind::EliteQuest ? Kind::Questing : kind; }
// A questing group's purpose, or an elite request that quests on after it: its group is the questing board's and
// outlives the request
inline bool QuestingParty(Kind kind) { return AfterReady(kind) == Kind::Questing; }
// A Ready purpose of `from` may take a request of `to` (WS3b): a questing group asks for an elite quest's helpers
// through its own purpose, which assembles again and comes back at Ready; or for a dungeon (dungeons WD26, WD.32),
// which runs and returns to questing at its end. A person's company goes to a dungeon the same way (groups-3 GC8), but
// under a bot as its asker, and ends there: CompanyRules::Step makes the group a company again
inline bool ReopensAs(Kind from, Kind to)
{
    return (from == Kind::Questing && (to == Kind::EliteQuest || to == Kind::Dungeon)) ||
           (from == Kind::Company && to == Kind::Dungeon);
}
// The kind a purpose that ends while its group lives goes on as (GroupPurposeMgr::QuestOn): its origin when it was
// reopened, else the kind it goes on as at Ready. The kind itself: it ends (a Company always: its origin is its aim; a
// company's dungeon too: a company is a person's, never its asker's)
inline Kind ReturnsAs(Purpose const& purpose)
{
    if (purpose.kind == Kind::Company)
        return Kind::Company;

    return purpose.origin != Kind::Meet && purpose.origin != Kind::Company ? purpose.origin : AfterReady(purpose.kind);
}
// The origin a stored purpose may hold: none, the kind it reopened from, or a Company's aim (questing, an elite quest)
inline bool OriginFits(Purpose const& purpose)
{
    if (purpose.kind == Kind::Company)
        return purpose.origin == Kind::Meet || purpose.origin == Kind::Questing || purpose.origin == Kind::EliteQuest;

    return purpose.origin == Kind::Meet || ReopensAs(purpose.origin, purpose.kind);
}

// Dungeons WD26 (WD.32): a questing group back from a dungeon keeps at most `limit` members (the questing rule,
// QuestGroupRules::MAX_MEMBERS): the last to join leave first (the group's member order; the recruits joined last),
// never one that may not be asked to (its asker, a player). `removable` in the group's order; the indices of the
// members that leave, last first
inline std::vector<size_t> QuestingLeavers(std::vector<bool> const& removable, size_t limit)
{
    std::vector<size_t> leavers;
    size_t count = removable.size();
    for (size_t i = removable.size(); i-- > 0 && count > limit;)
        if (removable[i])
        {
            leavers.push_back(i);
            --count;
        }
    return leavers;
}

// A kind with assembly seeks and gathers its members; one without (Questing, Company) is set for a party that exists,
// at Ready at once: its owner takes over from the start
inline bool Assembles(Kind kind) { return kind != Kind::Questing && kind != Kind::Company; }
// A kind with no deadline stores 0 (WS13a: Questing and Company end by their members, never by time; lab-clock shifts
// only deadlines above 0)
inline bool HasDeadline(Kind kind) { return kind != Kind::Questing && kind != Kind::Company; }
// A kind whose members plan as bots alone, every option and every errand (WS13a, WS.33; a company's keep their planner,
// groups-2 3.3); the others keep their members to Join and the sick wait while they live
inline bool MembersPlayFree(Kind kind) { return kind == Kind::Questing || kind == Kind::Company; }
// The group is gone (the core disbands it when one member would remain): a kind that ends at fewer than two members is
// done there, the others are cancelled
inline EndReason DisbandReason(Kind kind) { return kind == Kind::Questing ? EndReason::Done : EndReason::Cancelled; }

// A purpose set for a party that exists is on its way, at Ready for a kind without assembly; one set for a lone bot
// seeks members first
inline State InitialState(uint32_t group, Kind kind = Kind::Meet)
{
    if (!Assembles(kind))
        return State::Ready;

    return group ? State::Gathering : State::Assembling;
}

// The kinds whose party goes into the instance its target names, by the steps below (a raid: PvE development WPE34)
inline bool EntersInstance(Kind kind) { return kind == Kind::Dungeon || kind == Kind::Raid; }

// Dungeons WD5f: a Ready dungeon purpose holds its party at the meeting place until it sets out (DungeonWish::SetsOut).
// The step tells them apart, stored and published like an assembly's step, which the hand-over clears. A handed-over
// dungeon's steps, in order: 0 waits at the meeting place, SET_OUT_STEP goes in (WD6a), ALL_IN_STEP stands inside one
// instance for the driver's start (WD6b), RUN_STEP the driver started the run, or a raid ends before that (CloseWayIn):
// nobody goes in any more and no run starts
constexpr uint8_t SET_OUT_STEP = 1;
constexpr uint8_t ALL_IN_STEP = 2;
constexpr uint8_t RUN_STEP = 3;

inline bool WaitsToSetOut(Kind kind, State state, uint8_t step)
{
    return EntersInstance(kind) && state == State::Ready && step < SET_OUT_STEP;
}

// The members still meet: the party gathers, or its dungeon waits to set out. The one rule of DO_JOIN, the planner's
// Join and its snapshot, so a member that died, relogged or restarted while held comes back
inline bool StillMeeting(Kind kind, State state, uint8_t step)
{
    return state == State::Gathering || WaitsToSetOut(kind, state, step);
}

// Dungeons WD6a (WD.5): a set-out party's member goes in, by travel to its dungeon's entrance and through the portal,
// until it stands on the dungeon's map. The one rule of DO_JOIN, the planner's Join and its snapshot, so a member that
// died, relogged or restarted on the way gets its trip again. From ALL_IN_STEP on nobody goes in: a member that walks
// out after the run stays out. dungeonMap 0: the purpose names no catalogue dungeon
inline bool GoesIn(Kind kind, State state, uint8_t step, uint32_t dungeonMap, uint32_t botMap)
{
    return EntersInstance(kind) && state == State::Ready && step == SET_OUT_STEP && dungeonMap && botMap != dungeonMap;
}

// Dungeons WD6c (WD.15): how a member on its way in (GoesIn) gets there: its own trip to the entrance, or the dungeon
// finder's teleport where the catalogue row says finder for its faction; that member takes no trip and stands at the
// meeting place while the world thread queues its party.
// PvE development WPE34: a raid's leader goes in first and the others wait at the meeting place until it stands
// inside. The core sends a member to the copy its leader is bound to, and makes a new one where the leader has none, so
// forty at one door without the leader's copy would make several
enum class WayIn : uint8_t
{
    None,
    Walk,
    Finder,
    Behind
};

// leads: the bot leads its group, or has none. leaderIn: the group's leader stood inside (ViewEntry::leaderIn)
inline WayIn WayInOf(Kind kind, State state, uint8_t step, uint32_t dungeonMap, uint32_t botMap, bool finder,
                     bool leads, bool leaderIn)
{
    if (!GoesIn(kind, state, step, dungeonMap, botMap))
        return WayIn::None;
    if (finder)
        return WayIn::Finder;
    return kind == Kind::Raid && !leads && !leaderIn ? WayIn::Behind : WayIn::Walk;
}

// Dungeons-2 WE3: a member that stands on its run's map holds no trip of its own. From its entry (the set-out step
// onward, all in, running) the party is taken on by the driver; a join trip kept through the finder's teleport would
// resume after a wipe's rise and walk the member out again. The map and the step decide, not the life: a ghost inside
// is not out. A member on another map (a ghost on its way back, a leaver) keeps its behaviour. dungeonMap 0: the
// purpose names no catalogue dungeon
inline bool HoldsNoTrip(Kind kind, State state, uint8_t step, uint32_t dungeonMap, uint32_t botMap)
{
    return EntersInstance(kind) && state == State::Ready && step >= SET_OUT_STEP && dungeonMap && botMap == dungeonMap;
}

// Dungeons-3 WF13 (WF.6): one status inside a run. A member HoldsNoTrip speaks for has the status join for its
// purpose and no trip of a status, whichever way it came in and whatever it did before
enum class InsideMove : uint8_t
{
    Outside,  // not inside its run: the rule says nothing
    Keep,     // joins its run already and no status holds a trip
    EndTrip,  // joins its run already, but a status's trip is still held: the trip ends
    Join      // any other status: a status's trip ends, then join starts
};

// inside: HoldsNoTrip's answer. joinsRun: the status is join, in the party of this purpose. statusTrip: a trip is held
// and a status holds it (the follow code's trip is not the member's own and does not count)
inline InsideMove InsideMoveOf(bool inside, bool joinsRun, bool statusTrip)
{
    if (!inside)
        return InsideMove::Outside;
    if (!joinsRun)
        return InsideMove::Join;
    return statusTrip ? InsideMove::EndTrip : InsideMove::Keep;
}

// Dungeons-2 WE5: a set-out party whose run has not started boundSeconds after its set-out fails (EndReason::NeverIn),
// whatever kept a member out, or (dungeons-4 WJ1b) the driver from starting it once all were in; the set-out time is
// the manager's memory, so a restart starts the clock again. Other steps never pass it
inline bool EntryBoundPassed(uint8_t step, uint32_t setOutAt, uint32_t now, uint32_t boundSeconds)
{
    return (step == SET_OUT_STEP || step == ALL_IN_STEP) && now >= setOutAt && now - setOutAt >= boundSeconds;
}

// Dungeons-4 WJ16b: the core's answers at an instance's door, by Map::EnterState's value (the glue asserts the two
// passing ones against it)
constexpr uint8_t DOOR_MAX_PLAYERS = 9;
constexpr uint8_t DOOR_ZONE_IN_COMBAT = 10;
constexpr std::array<std::string_view, 12> DOOR_WORDS = {
    "can_enter", "already_in_map", "no_entry",           "uninstanced", "difficulty",     "not_in_raid",
    "corpse",    "bind_mismatch",  "too_many_instances", "max_players", "zone_in_combat", "unspecified"};
inline std::string_view DoorWord(uint8_t state)
{
    return state < DOOR_WORDS.size() ? DOOR_WORDS[state] : "unspecified";
}

// Passing: the instance is full or a boss fight is on, asked again within the party's bound. Every other refusal lasts
inline bool DoorPassing(uint8_t state) { return state == DOOR_MAX_PLAYERS || state == DOOR_ZONE_IN_COMBAT; }

// What a bot member's lasting refusal does to its party's attempt: only a set-out dungeon party's counts. With a person
// in the party the member stays outside (as one with no way in, groups-3 GC9); a party of bots ends never_in. An ended
// purpose is found no more, so a second report does nothing
enum class DoorMove : uint8_t
{
    None,
    StaysOutside,
    EndsParty
};
inline DoorMove DoorRefusalMove(Kind kind, uint8_t step, bool withPerson)
{
    if (kind != Kind::Dungeon || step != SET_OUT_STEP)
        return DoorMove::None;
    return withPerson ? DoorMove::StaysOutside : DoorMove::EndsParty;
}

// Dungeons-4 WJ23b: why the start of an all-in party's run was refused. A passing word (every one but no_tank and
// player) is waited for up to the party's entry bound; a lasting one, LASTING_START_SECONDS without another between,
// ends a party of bots
enum class StartWord : uint8_t
{
    None,  // nothing refused
    NotInWorld,
    MemberOffline,
    TankDead,
    TankAway,
    LeaderOutside,
    StartsHeld,  // a server stop is prepared or saved
    Other,
    NoTank,  // no member of the whole party, alive or dead, here or away, plays tank
    Player   // a person is in it
};
constexpr std::array<std::string_view, 10> START_WORDS = {"",          "not_in_world",   "member_offline", "tank_dead",
                                                          "tank_away", "leader_outside", "starts_held",    "other",
                                                          "no_tank",   "player"};
inline std::string_view StartWordName(StartWord word) { return START_WORDS[static_cast<std::size_t>(word)]; }
inline bool StartLasts(StartWord word) { return word == StartWord::NoTank || word == StartWord::Player; }

// The word of a party without a living tank bot on the reference's map, from a look at all its members.
// tankHere: a living tank there after all (the election's memo is old); unread: an offline member, no role to read
inline StartWord NoLeaderWord(bool anyTank, bool tankHere, bool tankAliveElsewhere, bool unread)
{
    if (tankHere)
        return StartWord::Other;
    if (tankAliveElsewhere)
        return StartWord::TankAway;
    if (anyTank)
        return StartWord::TankDead;
    return unread ? StartWord::MemberOffline : StartWord::NoTank;
}

constexpr uint32_t LASTING_START_SECONDS = 60;

// A party's last refused start: since when its word has stood without a break (0: broken, the next note counts anew)
struct StartRefusal
{
    StartWord word = StartWord::None;
    uint32_t since = 0;
};

// One refused start. True: the word is news
inline bool NoteStart(StartRefusal& held, StartWord word, uint32_t now)
{
    bool const news = held.word != word;
    if (news || !held.since)
        held.since = now;
    held.word = word;
    return news;
}

// A party with a person is that person's to end
inline bool StartEnds(StartRefusal const& held, bool withPerson, uint32_t now)
{
    return !withPerson && StartLasts(held.word) && held.since && now >= held.since &&
           now - held.since >= LASTING_START_SECONDS;
}

// Dungeons WD6c: what the world thread does for a set-out finder party at one pass
enum class FinderMove : uint8_t
{
    Wait,  // queued, a member inside or between maps, a member offline or a player leads: nothing now
    Join,  // the group joins the finder for its one dungeon
    Fail   // no group to queue, or its joins are spent: the purpose ends failed
};

// A purpose's joins per server run (the finder's queue is not stored): a queue lost after a join (a declined proposal,
// a member's logout) is joined again, up to this many times
constexpr uint32_t FINDER_JOINS = 3;

// group: the purpose has a group; ready: every member online and in world, the leader a bot; queued: the group's
// finder state is not none; inside: a member stands on the dungeon's map or is between maps
inline FinderMove FinderMoveOf(bool group, bool ready, bool queued, bool inside, uint32_t joins)
{
    if (!group)
        return FinderMove::Fail;
    if (queued || inside || !ready)
        return FinderMove::Wait;
    return joins < FINDER_JOINS ? FinderMove::Join : FinderMove::Fail;
}

// Dungeons WD6c: the finder's roles of a party from each member's own, in group order (the leader first): at most one
// tank, one healer and three damage dealers, as the finder's role check takes them (LFGMgr::CheckGroupRoles). A member
// keeps its own role while that role's slot is free; the others deal damage while a damage slot is free, so a party of
// fewer than five names no tank or healer that is none, and only then fill the tank's and the healer's
enum class FinderRole : uint8_t
{
    Tank,
    Healer,
    Damage
};

using FinderSeats = std::array<uint8_t, 3>;  // by FinderRole
constexpr FinderSeats FINDER_SEATS = {1, 1, 3};

inline std::vector<FinderRole> FinderRoles(std::vector<FinderRole> const& own, FinderSeats free = FINDER_SEATS)
{
    std::vector<FinderRole> roles(own.size(), FinderRole::Damage);
    std::vector<bool> placed(own.size(), false);
    for (size_t i = 0; i < own.size(); ++i)
    {
        uint8_t& slot = free[static_cast<size_t>(own[i])];
        if (!slot)
            continue;
        --slot;
        roles[i] = own[i];
        placed[i] = true;
    }
    for (size_t i = 0; i < own.size(); ++i)
    {
        if (placed[i])
            continue;
        for (FinderRole const role : {FinderRole::Damage, FinderRole::Tank, FinderRole::Healer})
        {
            uint8_t& slot = free[static_cast<size_t>(role)];
            if (!slot)
                continue;
            --slot;
            roles[i] = role;
            break;
        }
    }
    return roles;
}

constexpr uint8_t FinderBit(FinderRole role) { return static_cast<uint8_t>(1 << static_cast<uint8_t>(role)); }

// Groups-3 GC12: the roles the bots answer a role check with, in the order of `own`, their own roles. chosen: the
// roles the others picked (FinderBit masks), which stay theirs; the bots take the seats left (FinderRoles). Of a pick
// of several roles the one counts that leaves most bots their own. Picks that fit no party take no seat: the finder
// refuses them whatever the bots say
inline std::vector<FinderRole> PartyRoles(std::vector<uint8_t> const& chosen, std::vector<FinderRole> const& own)
{
    FinderSeats wanted = {0, 0, 0};
    for (FinderRole const role : own)
        ++wanted[static_cast<size_t>(role)];

    FinderSeats best = FINDER_SEATS;
    int most = -1;
    auto const seat = [&](auto const& next, size_t at, FinderSeats free) -> void
    {
        if (at == chosen.size())
        {
            int keeps = 0;
            for (size_t role = 0; role < free.size(); ++role)
                keeps += std::min(free[role], wanted[role]);
            if (keeps > most)
            {
                most = keeps;
                best = free;
            }
            return;
        }
        for (FinderRole const role : {FinderRole::Tank, FinderRole::Healer, FinderRole::Damage})
        {
            if (!(chosen[at] & FinderBit(role)) || !free[static_cast<size_t>(role)])
                continue;
            FinderSeats left = free;
            --left[static_cast<size_t>(role)];
            next(next, at + 1, left);
        }
    };
    seat(seat, 0, FINDER_SEATS);
    return FinderRoles(own, best);
}

// Dungeons WD6a (WD.21): what the world thread knows of a set-out party's member and its entry
enum class EntrySeen : uint8_t
{
    Unseen,   // not looked at yet
    Outside,  // seen off the dungeon's map
    Inside    // seen on it: its entry is noted
};

struct EntryLook
{
    EntrySeen next;
    bool row;  // the member's `enter` row is written now
};

// One look at a member: the first look on the dungeon's map after one off it writes the row, once per member and
// purpose; a member already inside at its first look (a restart) writes none, and one that leaves stays Inside
inline EntryLook LookAtEntry(EntrySeen seen, bool onDungeonMap)
{
    if (seen == EntrySeen::Inside || onDungeonMap)
        return {EntrySeen::Inside, seen == EntrySeen::Outside && onDungeonMap};
    return {EntrySeen::Outside, false};
}

// The whole minutes from a handed-over dungeon's Ready to now: its deadline lies runSeconds after the Ready (a console
// purpose handed over with the same seconds too)
inline uint32_t MinutesSinceReady(uint32_t deadline, uint32_t runSeconds, uint32_t now)
{
    uint32_t const ready = deadline > runSeconds ? deadline - runSeconds : 0;
    return now > ready ? (now - ready) / 60 : 0;
}

// Dungeons WD6b: one member of a set-out party as the world thread sees it
struct MemberPlace
{
    bool bot = false;      // an online bot (no player, no self-bot)
    bool settled = false;  // in world and not between maps
    uint32_t map = 0;
    uint32_t instance = 0;
    bool alive = true;
};

// Dungeons WD6b (WD.12): every member of the party's group stands in one instance of its dungeon, the driver's cue. A
// lone asker (group 0), a purpose without a catalogue dungeon, a player, an offline member and a member between maps
// keep it from being all in, and so does a dead one (dungeons-4 WJ1b). byPlace: a body inside counts as well, what a
// party that was all in is asked, since its body is raised where it lies
inline bool AllInside(uint32_t group, uint32_t dungeonMap, std::vector<MemberPlace> const& members,
                      bool byPlace = false)
{
    if (!group || !dungeonMap || members.empty())
        return false;

    uint32_t const instance = members.front().instance;
    for (MemberPlace const& member : members)
        if (!member.bot || !member.settled || member.map != dungeonMap || member.instance != instance ||
            (!byPlace && !member.alive))
            return false;
    return instance != 0;
}

// The most members that stand together in one instance of the map (`group check inside=`)
inline uint32_t MostInside(uint32_t map, std::vector<MemberPlace> const& members)
{
    auto const inside = [map](MemberPlace const& member)
    { return member.settled && member.map == map && member.instance; };
    uint32_t most = 0;
    for (MemberPlace const& first : members)
        if (inside(first))
            most = std::max<uint32_t>(
                most, std::count_if(members.begin(), members.end(), [&inside, &first](MemberPlace const& member)
                                    { return inside(member) && member.instance == first.instance; }));
    return most;
}

// The book's deadline rule: a kind with a deadline never stores 0, one without always does
inline bool DeadlineFits(Purpose const& purpose) { return HasDeadline(purpose.kind) == (purpose.deadline != 0); }

inline uint32_t SecondsLeft(Purpose const& purpose, uint32_t now)
{
    return purpose.deadline > now ? purpose.deadline - now : 0;
}

// Outdoor-pvp-objectives WOP22b: the party's visit goes on: each member's planner gives it the visit to the purpose's
// area (again after a death, a relog or a restart)
inline bool RunsObjective(Kind kind, State state) { return kind == Kind::Objective && state == State::Ready; }

// How long a purpose may go on after its hand-over at Ready; 0: for ever (a kind without a deadline)
constexpr uint32_t OBJECTIVE_RUN_SECONDS = 5400;
constexpr uint32_t RAID_RUN_SECONDS = 10800;  // WPE.18: three hours of running time
inline uint32_t RunSeconds(Kind kind, uint32_t dungeonSeconds)
{
    switch (kind)
    {
        case Kind::Dungeon:
            return dungeonSeconds;
        case Kind::Objective:
            return OBJECTIVE_RUN_SECONDS;
        case Kind::Raid:
            return RAID_RUN_SECONDS;
        default:
            return 0;
    }
}

// Dungeons-4 WJ25: the deadline of a purpose whose run resumed after a server stop. The stop does not count: what the
// run had left at the stop starts again now, at least RESUMED_LEAST_SECONDS
constexpr uint32_t RESUMED_LEAST_SECONDS = 60;
inline uint32_t ResumedDeadline(uint32_t now, uint32_t runSeconds, uint32_t elapsedSeconds)
{
    uint32_t const left = elapsedSeconds < runSeconds ? runSeconds - elapsedSeconds : 0;
    return now + std::max(left, RESUMED_LEAST_SECONDS);
}

// Dungeons-4 WJ25: a due purpose ends now, unless its saved run is still to be restored (a deadline is wall clock and
// passes during a stop) or a person's party makes it wait
inline bool EndsAtDeadline(bool awaitsRestore, bool personWaits) { return !awaitsRestore && !personWaits; }

// Dungeons-4 WJ25: the deadline of a purpose held until its members are out (leaveSeconds, the hold's bound): one
// that has passed would end it under them in the next pass
inline uint32_t HeldDeadline(uint32_t now, uint32_t deadline, uint32_t leaveSeconds)
{
    return deadline > now ? deadline : now + leaveSeconds;
}

// The members a party still needs to go on: more than half of what it set out with
constexpr uint32_t LeastMembers(uint32_t party) { return party / 2 + 1; }

// Dungeons WD5c: the driver's run end (mod-dungeon-clear) reaches a dungeon purpose or a raid's (WPE40), the visit's
// end (WOP22b) an objective's; done when all is cleared or the point taken, failed when the run ended without that
inline bool TakesRunEnd(Kind kind) { return EntersInstance(kind) || kind == Kind::Objective; }
inline EndReason RunEndReason(bool done) { return done ? EndReason::Done : EndReason::Failed; }

// Dungeons-4 WJ1b: a bot member that keeps its party's end waiting. inDungeon: it stands on a dungeon map or is
// between maps; a ghost outside whose corpse lies in a dungeon is on its way back to it and is not out either
inline bool NotOutYet(bool inDungeon, bool alive, bool corpseInDungeon)
{
    return inDungeon || (!alive && corpseInDungeon);
}

// The run end is held while a bot member still stands in a dungeon (NotOutYet): the release takes the members out of
// the group, and the core sends a member left without a group inside away after 60 s, in the middle of its walk out.
// The bound (seconds since the run ended) ends it anyway. True: end the purpose now
inline bool EndsHeldRun(bool anyInside, uint32_t heldSince, uint32_t now, uint32_t boundSeconds)
{
    return !anyInside || now - heldSince >= boundSeconds;
}

// PvE development WPE40: a raid ends between its fights; past its deadline a last fight gets this long
constexpr uint32_t RAID_LAST_FIGHT_SECONDS = 900;

// PvE development WPE40: what ends a raid from Ready on when its driver does not: its evening is over, or too few
// members are left. None: it goes on. least 0: its size is not known
inline EndReason RaidEnds(uint32_t members, uint32_t least, uint32_t deadline, uint32_t now, bool fighting)
{
    if (now >= deadline && (!fighting || now - deadline >= RAID_LAST_FIGHT_SECONDS))
        return EndReason::Deadline;
    return members < least && !fighting ? EndReason::TooFew : EndReason::None;
}

// The `Purpose ended` row's amount
inline int64_t EndCode(EndReason reason, uint8_t step)
{
    return static_cast<int64_t>(reason) + 256 * static_cast<int64_t>(reason == EndReason::Failed ? step : 0);
}

// The live purposes: at most one per asker and one per group id (0, no group yet, is shared). Every record in the
// book is live (not Ended) and has a deadline unless its kind has none; a kind without assembly holds a group and is
// Ready. End takes a record out, so nothing can end it twice. One owner, the
// world thread's manager; no lock.
class Book
{
public:
    enum class Result : uint8_t
    {
        Ok,
        AskerBusy,   // the asker has a live purpose
        GroupBusy,   // the group has a live purpose
        NoDeadline,  // deadline 0 (or not after now on a set) for a kind with one, not 0 for a kind without
        Invalid      // an unknown kind, an Ended state, or a kind without assembly that is not a Ready party
    };

    // A stored row at startup: no time check (an overdue one ends at the first pass)
    Result Admit(Purpose const& purpose)
    {
        if (!ValidKind(static_cast<uint8_t>(purpose.kind)) || purpose.state == State::Ended ||
            static_cast<uint8_t>(purpose.state) >= STATE_WORDS.size())
            return Result::Invalid;
        if (!Assembles(purpose.kind) && (!purpose.group || purpose.state != State::Ready))
            return Result::Invalid;
        if (!ValidKind(static_cast<uint8_t>(purpose.origin)) || !OriginFits(purpose))
            return Result::Invalid;
        if (!DeadlineFits(purpose))
            return Result::NoDeadline;
        if (_byAsker.count(purpose.asker))
            return Result::AskerBusy;
        if (purpose.group && _askerOfGroup.count(purpose.group))
            return Result::GroupBusy;

        Purpose& stored = _byAsker[purpose.asker];
        stored = purpose;
        stored.reason = EndReason::None;
        if (purpose.group)
            _askerOfGroup[purpose.group] = purpose.asker;

        return Result::Ok;
    }

    // A new purpose: its deadline must lie after now (a kind without one has none)
    Result Set(Purpose const& purpose, uint32_t now)
    {
        if (HasDeadline(purpose.kind) && purpose.deadline <= now)
            return Result::NoDeadline;

        return Admit(purpose);
    }

    // Groups-2 GR20 (group_aim): a live company's aim, its origin and target (CompanyRules::Aim), changes; its asker,
    // group and state stay. False when the asker has none or it is no company
    bool SetAim(uint32_t asker, Kind kind, uint32_t target)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || it->second.kind != Kind::Company)
            return false;

        it->second.origin = kind;
        it->second.target = target;
        return true;
    }

    // A legal move of a live purpose to a live state (Ended goes through End)
    bool Move(uint32_t asker, State to)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || to == State::Ended || !IsLegalMove(it->second.state, to))
            return false;

        it->second.state = to;
        return true;
    }

    // A questing group asks for what an elite quest lacks (WS3b) or for a dungeon (WD26): its Ready purpose takes the
    // request's kind, meeting place, target, deadline, needs and step and assembles again, remembering the kind it came
    // from (origin); its asker and group stay. A company's passes from its person to the request's asker, a bot
    // (groups-3 GC8). False when the asker has none, it is not Ready, the kinds do not reopen (ReopensAs), the deadline
    // does not fit the new kind, or a company's request names no free bot
    bool Reopen(uint32_t asker, Purpose const& request, uint32_t now)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || it->second.state != State::Ready || !ReopensAs(it->second.kind, request.kind) ||
            (HasDeadline(request.kind) ? request.deadline <= now : request.deadline != 0))
            return false;
        bool const company = it->second.kind == Kind::Company;
        if (company && (!request.asker || _byAsker.count(request.asker)))
            return false;

        Purpose& reopened = it->second;
        reopened.origin = reopened.kind;
        reopened.kind = request.kind;
        reopened.map = request.map;
        reopened.x = request.x;
        reopened.y = request.y;
        reopened.z = request.z;
        reopened.target = request.target;
        reopened.deadline = request.deadline;
        reopened.needs = request.needs;
        reopened.step = request.step;
        reopened.word = 0;
        reopened.state = State::Assembling;
        return !company || Reseat(asker, request.asker);
    }

    // Groups-3 GC9: a company's person walked into a catalogue dungeon: its purpose becomes the dungeon's under the
    // request's asker (Reopen), and since its party exists and stands at the entrance it is Ready and set out at once.
    // False when the purpose is no company's or Reopen refuses it
    bool WalkIn(uint32_t owner, Purpose const& request, uint32_t now)
    {
        Purpose const* held = ByAsker(owner);
        if (!held || held->kind != Kind::Company || request.kind != Kind::Dungeon || !Reopen(owner, request, now))
            return false;

        Purpose& dungeon = _byAsker.find(request.asker)->second;
        dungeon.state = State::Ready;
        dungeon.step = SET_OUT_STEP;
        return true;
    }

    // Assembly hands a Ready purpose of a kind that goes on to the kind's owner (dungeons WD5c, WS3b): it takes the
    // kind it goes on as (AfterReady), its needs and step are cleared, so a restart loads no request for it, and its
    // deadline becomes the owner's (0 for a kind without one); a kind without assembly forgets its origin (it is back),
    // a dungeon keeps it for its end. False when the asker has none, it is not Ready, its kind ends at Ready or has no
    // assembly (nothing to hand over), the deadline does not fit, or the next kind has no assembly and the purpose no
    // group
    bool HandOver(uint32_t asker, uint32_t deadline, uint32_t now)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || it->second.state != State::Ready || EndsAtReady(it->second.kind) ||
            !Assembles(it->second.kind))
            return false;
        Kind const next = AfterReady(it->second.kind);
        if ((HasDeadline(next) ? deadline <= now : deadline != 0) || (!Assembles(next) && !it->second.group))
            return false;

        it->second.kind = next;
        it->second.needs.clear();
        it->second.step = 0;
        it->second.deadline = deadline;
        if (!Assembles(next))
        {
            it->second.origin = Kind::Meet;
            it->second.word = 0;
        }
        return true;
    }

    // A purpose that ends while it holds a group and goes on as a kind without assembly (ReturnsAs): an elite request
    // ended before Ready (WS3b), or a questing group's dungeon at any end (dungeons WD26). The party goes on as that
    // kind at Ready, as a hand-over leaves it: no needs, no step, no deadline, no origin; the request's end is
    // assembly's. False when the asker has none, it holds no group, its kind ends at Ready, or it goes on as itself or
    // as a kind with assembly
    bool Return(uint32_t asker)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || !it->second.group || EndsAtReady(it->second.kind))
            return false;
        Kind const next = ReturnsAs(it->second);
        if (next == it->second.kind || Assembles(next))
            return false;

        Purpose& back = it->second;
        back.kind = next;
        back.state = State::Ready;
        back.needs.clear();
        back.step = 0;
        back.deadline = 0;
        back.origin = Kind::Meet;
        back.word = 0;
        return true;
    }

    // Assembly found the group of a group-0 purpose; refused when the group has one or the purpose a group already
    bool AttachGroup(uint32_t asker, uint32_t group)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || it->second.group || !group || _askerOfGroup.count(group))
            return false;

        it->second.group = group;
        _askerOfGroup[group] = asker;
        return true;
    }

    // Assembly takes a group of two apart (WS12d: its member cannot come, so the core disbands it): the purpose
    // goes on alone, group 0, and its next take makes a new group. False when the purpose has no group
    bool DetachGroup(uint32_t asker)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || !it->second.group)
            return false;

        _askerOfGroup.erase(it->second.group);
        it->second.group = 0;
        return true;
    }

    // Groups and guilds WS13c: the asker of a questing group left it while the group lives on, so the purpose passes
    // to another member (the one who left is free again, the group keeps its purpose). False when the asker has none
    // or `to` has a live purpose of its own
    bool Reseat(uint32_t asker, uint32_t to)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || !to || to == asker || _byAsker.count(to))
            return false;

        Purpose moved = std::move(it->second);
        _byAsker.erase(it);
        moved.asker = to;
        if (moved.group)
            _askerOfGroup[moved.group] = to;
        _byAsker.emplace(to, std::move(moved));
        return true;
    }

    // Groups-3 GC13: the person's word on a live dungeon's run; false when the asker has none or it is no dungeon
    bool SetWord(uint32_t asker, uint8_t word)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || it->second.kind != Kind::Dungeon)
            return false;

        it->second.word = word;
        return true;
    }

    // Assembly's needs and current step of a live purpose (WS12b); false when the asker has none
    bool SetNeeds(uint32_t asker, std::string const& needs, uint8_t step)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end())
            return false;

        it->second.needs = needs;
        it->second.step = step;
        return true;
    }

    // Dungeons WD5f: the held party sets out (step SET_OUT_STEP). False when the asker has none or it does not wait
    bool SetOut(uint32_t asker)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || !WaitsToSetOut(it->second.kind, it->second.state, it->second.step))
            return false;

        it->second.step = SET_OUT_STEP;
        return true;
    }

    // The askers whose dungeon waits to set out, in asker order
    std::vector<uint32_t> WaitingToSetOut() const
    {
        std::vector<uint32_t> waiting;
        for (auto const& [asker, purpose] : _byAsker)
            if (WaitsToSetOut(purpose.kind, purpose.state, purpose.step))
                waiting.push_back(asker);

        std::sort(waiting.begin(), waiting.end());
        return waiting;
    }

    // Dungeons WD6a: the askers whose dungeon party or raid set out, in asker order; upTo ALL_IN_STEP: those that wait
    // inside for the driver's start too
    std::vector<uint32_t> SetOutDungeons(uint8_t upTo = SET_OUT_STEP) const
    {
        std::vector<uint32_t> out;
        for (auto const& [asker, purpose] : _byAsker)
            if (EntersInstance(purpose.kind) && purpose.state == State::Ready && purpose.step >= SET_OUT_STEP &&
                purpose.step <= upTo)
                out.push_back(asker);

        std::sort(out.begin(), out.end());
        return out;
    }

    // Dungeons WD6b: every member of the set-out party stands inside (AllInside), ALL_IN_STEP. False when the asker
    // has none or its party is not set out
    bool AllIn(uint32_t asker) { return Advance(asker, SET_OUT_STEP, ALL_IN_STEP); }

    // Dungeons-4 WJ1b: a member of the all-in party is outside again before the run began: back to SET_OUT_STEP, the
    // one step that takes it in (GoesIn). The deadline stays. False when the asker has none or its party is not all in
    bool StepOut(uint32_t asker) { return Advance(asker, ALL_IN_STEP, SET_OUT_STEP); }

    // Dungeons-4 WJ25: a new deadline for a live purpose (a resumed run, a held end, a fixture's clock). False for a
    // purpose without one
    bool SetDeadline(uint32_t asker, uint32_t deadline)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || !HasDeadline(it->second.kind) || !deadline)
            return false;

        it->second.deadline = deadline;
        return true;
    }

    // Dungeons WD6b: the driver started the all-in party's run, RUN_STEP; once per purpose. False when the asker has
    // none or its party is not all in. Dungeons-2 WE5: the run's own deadline counts from here (the start row), not
    // from the hand-over at Ready, whose deadline bounded the way in
    bool RunStarted(uint32_t asker, uint32_t deadline)
    {
        if (!Advance(asker, ALL_IN_STEP, RUN_STEP))
            return false;
        _byAsker.find(asker)->second.deadline = deadline;
        return true;
    }

    // PvE development WPE40: the raids RaidEnds judges, in asker order
    std::vector<uint32_t> ReadyRaids() const
    {
        std::vector<uint32_t> raids;
        for (auto const& [asker, purpose] : _byAsker)
            if (purpose.kind == Kind::Raid && purpose.state == State::Ready)
                raids.push_back(asker);

        std::sort(raids.begin(), raids.end());
        return raids;
    }

    // PvE development WPE40: a raid whose end is held before its run started: RUN_STEP, so nobody goes in any more and
    // no driver starts. False when there was nothing to close
    bool CloseWayIn(uint32_t asker)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || !EntersInstance(it->second.kind) || it->second.state != State::Ready ||
            it->second.step >= RUN_STEP)
            return false;

        it->second.step = RUN_STEP;
        return true;
    }

    // Groups-3 GC19: a server stop ended the run of a party with a person, which is not saved over it: the party is
    // back at the set-out step, so that the person's entry and word start it anew. Groups-4 GD1: whatever its step, it
    // has a new deadline, since the stop may have outlasted the old one. False when the asker has none or its party was
    // not all in
    bool RunStopped(uint32_t asker, uint32_t deadline)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || it->second.kind != Kind::Dungeon)
            return false;

        it->second.deadline = deadline;
        if (it->second.state != State::Ready || it->second.step <= SET_OUT_STEP)
            return false;

        it->second.step = SET_OUT_STEP;
        return true;
    }

    // Takes the live purpose out and returns it ended with its reason; nothing when there is none (an end of an end)
    std::optional<Purpose> End(uint32_t asker, EndReason reason, uint8_t step = 0)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || reason == EndReason::None)
            return std::nullopt;

        Purpose ended = std::move(it->second);
        _byAsker.erase(it);
        if (ended.group)
            _askerOfGroup.erase(ended.group);

        ended.state = State::Ended;
        ended.reason = reason;
        ended.step = reason == EndReason::Failed ? step : 0;
        return ended;
    }

    Purpose const* ByAsker(uint32_t asker) const
    {
        auto const it = _byAsker.find(asker);
        return it == _byAsker.end() ? nullptr : &it->second;
    }

    Purpose const* ByGroup(uint32_t group) const
    {
        if (!group)
            return nullptr;

        auto const it = _askerOfGroup.find(group);
        return it == _askerOfGroup.end() ? nullptr : ByAsker(it->second);
    }

    // The askers whose deadline has come (deadline <= now; none without a deadline), in asker order
    std::vector<uint32_t> Due(uint32_t now) const
    {
        std::vector<uint32_t> due;
        for (auto const& [asker, purpose] : _byAsker)
            if (purpose.deadline && purpose.deadline <= now)
                due.push_back(asker);

        std::sort(due.begin(), due.end());
        return due;
    }

    // Every live purpose, in asker order
    std::vector<Purpose const*> All() const
    {
        std::vector<Purpose const*> all;
        all.reserve(_byAsker.size());
        for (auto const& entry : _byAsker)
            all.push_back(&entry.second);

        std::sort(all.begin(), all.end(), [](Purpose const* a, Purpose const* b) { return a->asker < b->asker; });
        return all;
    }

    size_t Size() const { return _byAsker.size(); }

    // The book's invariant: every record live with its kind's deadline, keyed by its asker, one per group id both ways
    bool Holds() const
    {
        size_t grouped = 0;
        for (auto const& [asker, purpose] : _byAsker)
        {
            if (purpose.asker != asker || purpose.state == State::Ended || !DeadlineFits(purpose) ||
                !OriginFits(purpose))
                return false;
            if (!Assembles(purpose.kind) && (!purpose.group || purpose.state != State::Ready))
                return false;
            if (purpose.group)
            {
                ++grouped;
                auto const it = _askerOfGroup.find(purpose.group);
                if (it == _askerOfGroup.end() || it->second != asker)
                    return false;
            }
        }

        return grouped == _askerOfGroup.size();
    }

private:
    // A Ready dungeon's or raid's step from one value to the next; false when it has another
    bool Advance(uint32_t asker, uint8_t from, uint8_t to)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || !EntersInstance(it->second.kind) || it->second.state != State::Ready ||
            it->second.step != from)
            return false;

        it->second.step = to;
        return true;
    }

    std::unordered_map<uint32_t, Purpose> _byAsker;
    std::unordered_map<uint32_t, uint32_t> _askerOfGroup;
};

inline std::vector<std::string_view> Words(std::string_view text)
{
    std::vector<std::string_view> words;
    size_t pos = 0;
    while (pos < text.size())
    {
        size_t const start = text.find_first_not_of(" \t", pos);
        if (start == std::string_view::npos)
            break;
        size_t const end = std::min(text.find_first_of(" \t", start), text.size());
        words.push_back(text.substr(start, end - start));
        pos = end;
    }

    return words;
}

inline bool ParseUint(std::string_view word, uint32_t& value)
{
    if (word.empty())
        return false;
    auto const result = std::from_chars(word.data(), word.data() + word.size(), value);
    return result.ec == std::errc() && result.ptr == word.data() + word.size();
}

inline bool ParseFloat(std::string_view word, float& value)
{
    if (word.empty() || word.size() > 31)
        return false;
    std::string const text(word);
    char* end = nullptr;
    value = std::strtof(text.c_str(), &end);
    return end == text.c_str() + text.size();
}

// The console's set after the bot's name: <kind> <map> <x> <y> <z> [<seconds> [<target>]]
struct SetOrder
{
    Kind kind = Kind::Meet;
    uint32_t map = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    uint32_t seconds = DEFAULT_DEADLINE_SECONDS;
    // The kind's target: assembly's (WS12b), or the console's for a dungeon (WD6a: a catalogue id, the purpose is set
    // Ready at once); the needs text and the first step are assembly's only
    uint32_t target = 0;
    std::string needs;
    uint8_t step = 0;
};

// Empty on success, else what is wrong
inline std::string ParseSet(std::string_view text, SetOrder& order)
{
    std::vector<std::string_view> const words = Words(text);
    if (words.size() < 5 || words.size() > 7)
        return "wants <kind> <map> <x> <y> <z> [<seconds> [<target>]]";

    std::optional<Kind> const kind = ParseKind(words[0]);
    if (!kind)
        return "unknown kind " + std::string(words[0]);
    order.kind = *kind;
    if (!ParseUint(words[1], order.map) || !ParseFloat(words[2], order.x) || !ParseFloat(words[3], order.y) ||
        !ParseFloat(words[4], order.z))
        return "map and place must be numbers";

    order.seconds = DEFAULT_DEADLINE_SECONDS;
    if (words.size() >= 6 &&
        (!ParseUint(words[5], order.seconds) || !order.seconds || order.seconds > MAX_DEADLINE_SECONDS))
        return "seconds must be 1 to " + std::to_string(MAX_DEADLINE_SECONDS);

    order.target = 0;
    if (words.size() == 7)
    {
        if (order.kind != Kind::Dungeon)
            return "only a dungeon takes a target";
        if (!ParseUint(words[6], order.target) || !order.target)
            return "the target must be a catalogue id";
    }

    return "";
}

// A group's members by the role their spec fills (PlayerbotAI::IsTank, else IsHeal, by spec; the rest deal damage)
struct RoleCount
{
    uint32_t tanks = 0;
    uint32_t healers = 0;
    uint32_t damage = 0;
};

inline bool operator==(RoleCount const& a, RoleCount const& b)
{
    return a.tanks == b.tanks && a.healers == b.healers && a.damage == b.damage;
}

// tanks/healers/damage, as the check's key reads it
inline std::string RoleText(RoleCount const& roles)
{
    return std::to_string(roles.tanks) + "/" + std::to_string(roles.healers) + "/" + std::to_string(roles.damage);
}

inline bool ParseRoleCount(std::string_view text, RoleCount& roles)
{
    size_t const first = text.find('/');
    size_t const second = first == std::string_view::npos ? first : text.find('/', first + 1);
    if (second == std::string_view::npos)
        return false;

    RoleCount parsed;
    if (!ParseUint(text.substr(0, first), parsed.tanks) ||
        !ParseUint(text.substr(first + 1, second - first - 1), parsed.healers) ||
        !ParseUint(text.substr(second + 1), parsed.damage))
        return false;
    roles = parsed;
    return true;
}

// inside=<map>/<n>: n of the group's members, persons too, stand together in one instance of the map
struct InsideWant
{
    uint32_t map = 0;
    uint32_t members = 0;
};

// `group check <bot> <expr>`: members=N purpose=<kind>|none state=<state> roles=T/H/D (the group's members by spec,
// the bot alone without a group) inside=<map>/<n>, each optional, at least one
struct CheckWants
{
    std::optional<InsideWant> inside;
    std::optional<uint32_t> members;
    bool purposeWanted = false;
    std::optional<Kind> purpose;  // with purposeWanted: none when empty
    std::optional<State> state;
    std::optional<RoleCount> roles;
};

inline bool ParseCheck(std::string_view text, CheckWants& wants)
{
    std::vector<std::string_view> const words = Words(text);
    if (words.empty())
        return false;

    for (std::string_view const word : words)
    {
        size_t const eq = word.find('=');
        if (eq == std::string_view::npos)
            return false;
        std::string_view const key = word.substr(0, eq);
        std::string_view const value = word.substr(eq + 1);
        if (key == "members")
        {
            uint32_t members = 0;
            if (!ParseUint(value, members))
                return false;
            wants.members = members;
        }
        else if (key == "purpose")
        {
            wants.purposeWanted = true;
            if (value != "none")
            {
                wants.purpose = ParseKind(value);
                if (!wants.purpose)
                    return false;
            }
        }
        else if (key == "state")
        {
            wants.state = ParseState(value);
            if (!wants.state)
                return false;
        }
        else if (key == "roles")
        {
            RoleCount roles;
            if (!ParseRoleCount(value, roles))
                return false;
            wants.roles = roles;
        }
        else if (key == "inside")
        {
            size_t const slash = value.find('/');
            InsideWant inside;
            if (slash == std::string_view::npos || !ParseUint(value.substr(0, slash), inside.map) ||
                !ParseUint(value.substr(slash + 1), inside.members))
                return false;
            wants.inside = inside;
        }
        else
            return false;
    }

    return true;
}

// The mismatches of a check ("; " between them), empty when every want holds. purpose: the live purpose of the bot's
// group (or its own while it has no group), null when none; roles: the group's members by spec; places: where they
// stand
inline std::string CheckGaps(CheckWants const& wants, uint32_t members, Purpose const* purpose, RoleCount const& roles,
                             std::vector<MemberPlace> const& places = {})
{
    std::string gaps;
    auto const add = [&gaps](std::string const& part) { gaps += gaps.empty() ? part : "; " + part; };
    if (wants.members && *wants.members != members)
        add("members want " + std::to_string(*wants.members) + " got " + std::to_string(members));

    std::string const got = purpose ? std::string(KindWord(purpose->kind)) : "none";
    if (wants.purposeWanted)
    {
        std::string const want = wants.purpose ? std::string(KindWord(*wants.purpose)) : "none";
        if (want != got)
            add("purpose want " + want + " got " + got);
    }

    if (wants.state && (!purpose || purpose->state != *wants.state))
        add("state want " + std::string(StateWord(*wants.state)) + " got " +
            (purpose ? std::string(StateWord(purpose->state)) : "none"));
    if (wants.roles && !(*wants.roles == roles))
        add("roles want " + RoleText(*wants.roles) + " got " + RoleText(roles));
    if (wants.inside)
        if (uint32_t const most = MostInside(wants.inside->map, places); most != wants.inside->members)
            add("inside " + std::to_string(wants.inside->map) + " want " + std::to_string(wants.inside->members) +
                " got " + std::to_string(most));

    return gaps;
}
}  // namespace GroupPurposeRules

#endif
