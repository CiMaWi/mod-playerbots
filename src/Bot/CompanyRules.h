/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_COMPANYRULES_H
#define _PLAYERBOT_COMPANYRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "GroupPurposeRules.h"

// The user's group (groups-2 GR11, plan section 3.2, decision GR.6): a group that holds a person and a random bot has
// the purpose kind Company, owned by the person and set and ended by membership. Game-free: who makes a company, its
// set, replace and end, the bot seats, and the master, command level and lead a bot gives; the selftest
// company-rules-selftest.cpp compiles it
namespace CompanyRules
{
using GroupPurposeRules::EndReason;
using GroupPurposeRules::Kind;
using GroupPurposeRules::Purpose;

// A person is a real player at a game client (the test player counts); a self bot is a person's own character under
// bot control, an account bot their alt: both keep upstream's master and commands, only random bots lose them
enum class Who : uint8_t
{
    Person,
    RandomBot,
    SelfBot,
    AccountBot
};

struct Member
{
    uint32_t guid = 0;
    Who who = Who::RandomBot;
    bool leader = false;
};
using Roster = std::vector<Member>;  // in the group's member order

// What the game knows of a group member (GroupPurposeMgr's roster, groups-2 GR12a): `person` is IsPersonPlayer (a
// client or the test player), `selfBot` IsSelfBot, `randomBot` a random bot's account. An offline member is known by
// its account only: a random bot's, else a person (a person's alts log out with their owner)
struct Facts
{
    bool online = true;
    bool person = false;
    bool selfBot = false;
    bool randomBot = false;
};

inline Who WhoOf(Facts const& facts)
{
    if (!facts.online)
        return facts.randomBot ? Who::RandomBot : Who::Person;
    if (facts.selfBot)
        return Who::SelfBot;
    if (facts.person)
        return Who::Person;

    return facts.randomBot ? Who::RandomBot : Who::AccountBot;
}

// A person's group holds this many bots at most: the cap counts bots, not members (WS.3, QuestGroupRules::MAX_MEMBERS)
constexpr size_t MAX_BOTS = 4;

inline bool Holds(Roster const& roster, Who who)
{
    return std::any_of(roster.begin(), roster.end(), [who](Member const& member) { return member.who == who; });
}

inline bool InRoster(Roster const& roster, uint32_t guid)
{
    return std::any_of(roster.begin(), roster.end(), [guid](Member const& member) { return member.guid == guid; });
}

// The first person in the group's order; 0 for none
inline uint32_t FirstPerson(Roster const& roster)
{
    for (Member const& member : roster)
        if (member.who == Who::Person)
            return member.guid;

    return 0;
}

inline bool IsCompany(Roster const& roster) { return Holds(roster, Who::Person) && Holds(roster, Who::RandomBot); }

// The seats the cap counts: every member but the persons
inline size_t BotSeats(Roster const& roster)
{
    return static_cast<size_t>(
        std::count_if(roster.begin(), roster.end(), [](Member const& member) { return member.who != Who::Person; }));
}

// Another bot is declined (full)
inline bool Full(Roster const& roster) { return BotSeats(roster) >= MAX_BOTS; }

// The member a bot-led company hands the lead to: its first person in group order; 0 while a person leads or the group
// is no company
inline uint32_t LeadTo(Roster const& roster)
{
    if (!IsCompany(roster))
        return 0;
    auto const leader = std::find_if(roster.begin(), roster.end(), [](Member const& member) { return member.leader; });
    if (leader != roster.end() && leader->who == Who::Person)
        return 0;

    return FirstPerson(roster);
}

// What a company serves: the purpose it replaced, stored as the record's origin and target
struct Aim
{
    Kind kind = Kind::Meet;  // Meet (stored 0): none
    uint32_t target = 0;     // an elite quest's id
};

// Questing, an elite quest with its quest, or none (a meeting)
inline Aim AimOf(Purpose const& replaced)
{
    switch (replaced.kind)
    {
        case Kind::Questing:
            return {Kind::Questing, 0};
        case Kind::EliteQuest:
            return {Kind::EliteQuest, replaced.target};
        default:
            return {};
    }
}

// The company's record: its owner is the asker, Ready at once, no deadline
inline Purpose MakeCompany(uint32_t owner, uint32_t group, Aim aim)
{
    Purpose company;
    company.asker = owner;
    company.group = group;
    company.kind = Kind::Company;
    company.state = GroupPurposeRules::InitialState(group, Kind::Company);
    company.origin = aim.kind;
    company.target = aim.target;
    return company;
}

// Groups-2 GR20 (group_aim): what the person may name as its company's aim: questing (quest 0), an elite quest of the
// bot's log that asks a group, or a dungeon (groups-3 GC10). NotCompany: the bot's group holds no company; NotOwner:
// the person does not own it; NotGroup: the named quest asks no group; NoRoom: the group is above a dungeon's five or a
// raid; Level, NoWay, NotThere: no bot of the company goes there (DungeonCompanyRules::CompanyReply)
enum class AimReply : uint8_t
{
    Set,
    NotCompany,
    NotOwner,
    NotGroup,
    NoRoom,
    Level,
    NoWay,
    NotThere
};

struct AimAsk
{
    bool company = false;                 // the bot's group holds a company
    bool owner = false;                   // the person owns it
    uint32_t quest = 0;                   // 0: questing
    bool groupQuest = false;              // the quest asks a group (elite, or suggested for more than one player)
    uint32_t dungeon = 0;                 // a dungeon's finder id instead of a quest
    bool room = true;                     // the group is no raid and at most a dungeon's five
    AimReply reply = AimReply::NotThere;  // the company's answer to the dungeon
};

inline AimReply AimAsked(AimAsk const& ask)
{
    if (!ask.company)
        return AimReply::NotCompany;
    if (!ask.owner)
        return AimReply::NotOwner;
    if (ask.dungeon)
        return ask.room ? ask.reply : AimReply::NoRoom;
    if (ask.quest && !ask.groupQuest)
        return AimReply::NotGroup;
    return AimReply::Set;
}

// The aim group_aim sets: questing for quest 0, else the elite quest
inline Aim AimFor(uint32_t quest) { return quest ? Aim{Kind::EliteQuest, quest} : Aim{Kind::Questing, 0}; }

// Groups-2 GR20 (plan 3.7): a company whose aim is an elite quest keeps the member that still holds that quest open,
// whatever its review said: the stay rule counts the aim's target. Without such an aim the review decides
inline bool StaysFor(bool reviewStays, uint32_t aimQuest, bool aimQuestOpen)
{
    return reviewStays || (aimQuest && aimQuestOpen);
}

// Groups-3 GC4 (GR.6): an order to do the quest the company aims at, still open, takes no member off the company's
// plan: the person leads there. Another quest, or the aim's once it is done (its hand-in), is ordered as ever
inline bool HoldsQuestOrder(uint32_t aimQuest, uint32_t quest, bool questOpen)
{
    return aimQuest && quest == aimQuest && questOpen;
}

// Groups-2 GR20 (follow in a company): the reach its plan pins the members within around the person while the person
// asked them to follow (QuestGroupBoard::FollowReach), instead of QuestGroup PersonReachYards. A tuning value the
// nights read: above the key's floor of 10 yards, so the pin still finds a node
constexpr float FOLLOW_REACH_YARDS = 30.0f;

// Groups-2 GR20 (U3 review, Settle first 1): a person's invitation of a random bot passes the server's own gates before
// the plan prices it, and the conversation's yes passes them too: invitations on (GroupInvitationPermission above 0)
// and no battleground queue (a guild mate's invitation excepted, as PlayerbotSecurity::LevelFor has it). LevelFor's
// level and gear terms are the price's (level, gain), so a priced invitation does not ask them; the caller declines
// the other faction
inline bool PersonInviteOpen(int32_t permission, bool bgQueued, bool sameGuild)
{
    return permission > 0 && (!bgQueued || sameGuild);
}

// Whether the bot tells the person its answer (StarterMgr::OnAnswer): a decline always, a take only once the bot
// joined. A take of an invitation that expired or was cancelled joins nothing and says nothing
inline bool AnswerSaid(bool take, bool joined) { return !take || joined; }

// PurposeEnded: the group's own purpose ended or returned (a dungeon's run end)
enum class Event : uint8_t
{
    Join,
    Leave,
    Disband,
    PurposeEnded
};

enum class Move : uint8_t
{
    None,
    Set,      // a company for the group, which held no purpose
    Replace,  // the held purpose ends `reason` (replaced), a company with its aim takes the group
    End,      // the company ends `reason`
    Reown     // the owner left, a person stays: `owner` owns the company
};

struct Outcome
{
    Move move = Move::None;
    EndReason reason = EndReason::None;
    Aim aim;
    uint32_t owner = 0;
};

// One change against the purpose the group holds (nullptr: none), `after` the roster once it happened. A company lives
// exactly while a person and a random bot share the group, beside no dungeon purpose (never replaced); its owner is
// the first person at its set and stays while in the group. Bot-only groups, and persons with their own bots, move
// nothing
inline Outcome Step(Purpose const* held, Event event, Roster const& after)
{
    Outcome outcome;
    bool const company = held && held->kind == Kind::Company;
    if (event == Event::Disband)
    {
        if (company)
        {
            outcome.move = Move::End;
            outcome.reason = GroupPurposeRules::DisbandReason(Kind::Company);
        }
        return outcome;
    }

    if (company)
    {
        uint32_t const first = FirstPerson(after);
        if (!first)
        {
            outcome.move = Move::End;
            outcome.reason = EndReason::PersonLeft;
        }
        else if (!Holds(after, Who::RandomBot))
        {
            outcome.move = Move::End;
            outcome.reason = EndReason::LostMember;
        }
        else if (!InRoster(after, held->asker))
        {
            outcome.move = Move::Reown;
            outcome.owner = first;
        }
        return outcome;
    }

    if (!IsCompany(after) || (held && held->kind == Kind::Dungeon))
        return outcome;

    outcome.owner = FirstPerson(after);
    if (held)
    {
        outcome.move = Move::Replace;
        outcome.reason = EndReason::Replaced;
        outcome.aim = AimOf(*held);
    }
    else
        outcome.move = Move::Set;

    return outcome;
}

// The bot members leave with the company's end (GroupPurposeMgr::EndPurpose's release): only at its last person's
// leave, as every purpose's end releases its members; a disbanded group is gone, and a lost random bot leaves the
// person and their own bots together
inline bool Releases(Outcome const& outcome)
{
    return outcome.move == Move::End && outcome.reason == EndReason::PersonLeft;
}

// Whether a purpose's end, asked to release its bots, does (GroupPurposeMgr::EndPurpose): a dungeon's party with a
// person stays together, as the person's company again (groups-3 GC8, GC.4)
inline bool ReleasesAtEnd(bool release, Kind ended, bool withPerson)
{
    return release && !(withPerson && ended == Kind::Dungeon);
}

// Groups-3 GC19: an item a bot would only sell and cannot use itself is left to a person in the roll that can use it.
// needs: the bot's vote is a need
inline bool LeavesRoll(bool needs, bool botCanUse, bool personCanUse) { return !needs && !botCanUse && personCanUse; }

// Whether a purpose's end asks Step for the group that lives on (GroupPurposeMgr::EndPurpose): `returned`, the purpose
// went back to questing (a dungeon's run end, an elite request's: QuestOn); else one that ended without its release,
// but not the company's own end nor the replace that makes one. A release takes the members out, but for a dungeon's
// party with a person (withPerson, ReleasesAtEnd)
inline bool AsksAfterEnd(bool returned, bool release, Kind ended, EndReason reason, bool withPerson = false)
{
    if (returned)
        return true;

    return !ReleasesAtEnd(release, ended, withPerson) && ended != Kind::Company && reason != EndReason::Replaced;
}

// Whether a bot takes a master at all (the accept, a real player's login beside it): never a random bot
inline bool TakesMaster(Who bot) { return bot != Who::RandomBot; }

// Groups-3 GC4: whom a bot follows, as its conversation is told: its master; without one, the group's leader for a bot
// that takes a master, and for a random bot the person of its company who asked it to follow (`asked`: 0 while the
// board holds no follow reach). 0 for nobody
inline uint64_t Followed(Who bot, uint64_t master, uint64_t leader, uint64_t asked)
{
    if (master)
        return master;

    return TakesMaster(bot) ? leader : asked;
}

// The master a bot takes in its group (PlayerbotAI::FindNewMaster outside a battleground): none for a random bot;
// upstream's for the others: the leader when a person or a self bot leads, else the first other person or self bot in
// group order; 0 for none
inline uint32_t MasterFor(Who bot, uint32_t botGuid, Roster const& roster)
{
    if (!TakesMaster(bot))
        return 0;
    auto const plays = [](Who who) { return who == Who::Person || who == Who::SelfBot; };
    auto const leader = std::find_if(roster.begin(), roster.end(), [](Member const& member) { return member.leader; });
    if (leader != roster.end() && plays(leader->who))
        return leader->guid;
    for (Member const& member : roster)
        if (member.guid != botGuid && plays(member.who))
            return member.guid;

    return 0;
}

// Whether a dead bot in a group waits to be raised instead of releasing at once (AutoReleaseSpiritAction): a bot whose
// master is a person waits, as upstream; a random bot has no master, so it waits while a person shares its group (a
// company). Account alts and self bots keep upstream's master test. GC6 (GR.24): a random bot's wait ends once both its
// death and its group's last fight lie raiseSeconds back; it then releases and runs back
inline bool WaitsForRaise(Who bot, bool masterIsPerson, Roster const& roster, uint32_t sinceDeathSeconds,
                          uint32_t sinceFightSeconds, uint32_t raiseSeconds)
{
    if (bot != Who::RandomBot)
        return masterIsPerson;

    if (!masterIsPerson && !Holds(roster, Who::Person))
        return false;

    return sinceDeathSeconds < raiseSeconds || sinceFightSeconds < raiseSeconds;
}

// Groups-3 GC17: beside whom a dead bot waits for its raise: the group's leader, and a bot that leads itself its
// master, so that one whose person went on without it still releases. 0: a random bot that leads, which only the bound
// ends
inline uint64_t WaitsBeside(uint64_t bot, uint64_t leader, uint64_t master) { return leader == bot ? master : leader; }

// Whether a dead bot in a group releases now. The wait for the raise is asked first, also for a bot that leads the
// group: the others release once their leader has, and a living healer would stand alone. waits: WaitsForRaise.
// beside, outOfSight: the one it waits beside is in the bot's own dungeon or raid, or out of sight
inline bool ReleasesNow(bool hasLeader, bool waits, bool beside, bool outOfSight)
{
    return !hasLeader || !waits || (!beside && outOfSight);
}

// GC5 (GR.23): whether a bot stands with a person, so nothing takes it away unsaid: a bot whose master is a person, as
// before (an account alt), and a member of a company (random bots, which have no master) or of a dungeon party with a
// person (GC8). `purpose` is the cached kind of the bot's group purpose, withPerson the view's
inline bool StandsWithPerson(bool masterIsPerson, std::optional<Kind> const& purpose, bool withPerson = false)
{
    return masterIsPerson || purpose == Kind::Company || (withPerson && purpose == Kind::Dungeon);
}

// GC7 (GR.25): the user's packets that also reach the random bots of their own group; every other packet of theirs is
// an order and stays with their master-bound bots. The numbers are Opcodes.h's (checked in Playerbots.cpp)
constexpr uint16_t OPCODE_PUSH_QUEST_TO_PARTY = 0x19D;
constexpr uint16_t OPCODE_RAID_READY_CHECK = 0x322;
constexpr uint16_t OPCODE_RAID_READY_CHECK_FINISHED = 0x3C6;

inline bool ReachesCompany(uint16_t opcode)
{
    return opcode == OPCODE_PUSH_QUEST_TO_PARTY || opcode == OPCODE_RAID_READY_CHECK ||
           opcode == OPCODE_RAID_READY_CHECK_FINISHED;
}

// GC7: whether a bot leaves a dungeon key to a person: it answers to another person (their alt), or a person is in its
// group; a self bot loots keys for itself
inline bool LeavesKeyToPerson(bool selfBot, bool otherPersonMaster, bool personInGroup)
{
    return !selfBot && (otherPersonMaster || personInGroup);
}

// PlayerbotSecurityLevel's numbers
enum class Level : uint8_t
{
    DenyAll = 0,
    Talk = 1,
    Invite = 2,
    AllowAll = 3
};

// The level a sender's command reaches (PlayerbotSecurity::LevelFor): a GM's reaches every bot; a random bot only talks
// to everyone else; nullopt: upstream's answer
inline std::optional<Level> CommandLevel(Who bot, bool senderIsGM)
{
    if (senderIsGM)
        return Level::AllowAll;
    if (bot == Who::RandomBot)
        return Level::Talk;

    return std::nullopt;
}

// Groups-2 GR13 (plan 3.3, GR.7): what a company member's planner option is to its company. The company set is run
// without asking: its share near the person (the board's plan: quest targets, takes and hand-ins within the pin's
// reach, GroupRoute::Build), the way to the person (the share once the person left the reach) and the fight at hand
// (a mate's or the person's, through the quest look). Every other option (an errand, a zone or far move, a grind, a
// gather, a join, a dungeon, leaving) is outside: the member does not start it (GR15 makes it a wish)
enum class PlanOption : uint8_t
{
    Share,
    ToPerson,
    FightAtHand,
    Outside,
    Count
};

inline bool CompanySet(PlanOption option)
{
    return option == PlanOption::Share || option == PlanOption::ToPerson || option == PlanOption::FightAtHand;
}

// Groups-2 GR15 (GR.9, plan 3.5): what a member wants beyond the company set is a wish, one record per member: its
// kind and class, what tells two wishes of a kind apart (`target`), its urgency, its state and its clocks. An own need
// and a leave are said, then done after the grace unless the person holds them; a group's choice is said by one
// member for the group and never done without the person's word
enum class WishClass : uint8_t
{
    None,
    OwnNeed,     // an errand, a class quest elsewhere, the forced hearth: an interlude, back to the person after it
    Leaving,     // the stay rule says no, the activity changes, another offer ranks first: final
    GroupChoice  // the next place, the far move, the group's service stop, a quest to share, a dungeon's start, its end
};

enum class WishKind : uint8_t
{
    None,
    Errand,       // repair, sell, bags, train, mail, bank, auction; the stone home at the no-option bound
    ClassQuest,   // a class quest elsewhere
    Hearth,       // the forced hearth to a home inn
    StayNo,       // the stay rule's two routes (WS.36, the person a member) say staying no longer pays
    Activity,     // the planner's activity changes in principle (WS.5): a dungeon's or an elite quest's party, the gap
    Offer,        // another offer ranks first (an assembly's seat, WS.77)
    Share,        // a quest of the member's the person or a mate lacks (target: the quest)
    NextPlace,    // the free plan's next stop (target: its node)
    FarMove,      // the free plan's far move (target: its zone)
    ServiceStop,  // the free plan's service stop
    // Groups-3 GC13, a dungeon party's questions to its person (DungeonCompanyRules::RunWish; target: the occasion)
    StartRun,      // all are in: shall the run start, or start again after a wipe
    LeaveDungeon,  // the person is long gone, or the party died twice at one place: shall it leave
    Count
};

// One word per line (clang-format would pack them)
// clang-format off
constexpr std::array<char const*, static_cast<size_t>(WishKind::Count)> WISH_KIND_WORDS = {
    "none",
    "errand",
    "class_quest",
    "hearth",
    "stay_no",
    "activity",
    "offer",
    "share",
    "next_place",
    "far_move",
    "service_stop",
    "start_run",
    "leave_dungeon"};
// clang-format on
constexpr std::array<char const*, 4> WISH_CLASS_WORDS = {"none", "own_need", "leaving", "group_choice"};

inline char const* WishKindWord(WishKind kind)
{
    auto const index = static_cast<size_t>(kind);
    return index < WISH_KIND_WORDS.size() ? WISH_KIND_WORDS[index] : "none";
}

inline WishClass ClassOf(WishKind kind)
{
    switch (kind)
    {
        case WishKind::Errand:
        case WishKind::ClassQuest:
        case WishKind::Hearth:
            return WishClass::OwnNeed;
        case WishKind::StayNo:
        case WishKind::Activity:
        case WishKind::Offer:
            return WishClass::Leaving;
        case WishKind::Share:
        case WishKind::NextPlace:
        case WishKind::FarMove:
        case WishKind::ServiceStop:
        case WishKind::StartRun:
        case WishKind::LeaveDungeon:
            return WishClass::GroupChoice;
        default:
            return WishClass::None;
    }
}

// Groups-3 GC13 (GC.7, GC.8): a wish the whole party waits on. It is said once per occasion (its target), waits for the
// person's word however long, and a "wait" holds it without an end
inline bool AsksPerson(WishKind kind) { return kind == WishKind::StartRun || kind == WishKind::LeaveDungeon; }

inline char const* WishClassWord(WishClass cls)
{
    auto const index = static_cast<size_t>(cls);
    return index < WISH_CLASS_WORDS.size() ? WISH_CLASS_WORDS[index] : "none";
}

// The member's first-ranked option outside the company set, by what it is (the goal model's WantOf): an errand or bag
// buy, a class quest, the hearth, a Join to an offer, another purpose's party (a dungeon, an elite quest), anything
// else (a grind, a gather, a fishing or craft trip, a zone or far move: no wish of its own; the stay rule and the free
// plan speak for them)
enum class Want : uint8_t
{
    None,
    Errand,
    ClassQuest,
    Hearth,
    Offer,
    Purpose,
    Other
};

// An own need's option: it passes the company gate once its wish is going (Passes)
inline bool OwnNeed(Want want) { return want == Want::Errand || want == Want::ClassQuest || want == Want::Hearth; }

// The plan the group would follow if free (GroupRoute's free plan) against the pinned one: what it would do next
struct FreePlan
{
    bool share = false;  // a quest of the member's worth sharing with the person or a mate
    uint32_t shareQuest = 0;
    bool nextPlace = false;  // its next stop is not where the person stands
    uint32_t nextNode = 0;
    bool farMove = false;
    uint32_t farZone = 0;
    bool serviceStop = false;
};

// Urgency: the need's level (ItemWorthRules NeedLevel: none, wanted, pressing, blocking); a leave and a group's choice
// carry none
constexpr uint8_t URGENCY_BLOCKING = 3;

struct WishInput
{
    Want top = Want::None;
    uint8_t urgency = 0;  // the top option's need level
    FreePlan free;
    bool stays = true;        // the stay rule: staying in the company still pays
    bool levelApart = false;  // the level gap to the person (WS.5) is beyond the group's
    bool voice = false;       // this member says the group's choices (Voice)
};

// The wish a member's plan gives now; kind None: no reason for one
struct WishNow
{
    WishKind kind = WishKind::None;
    uint32_t target = 0;
    uint8_t urgency = 0;
};

// The top outside option speaks first: an own need (it is the member's own); then a leave (an offer that ranks first,
// the stay rule's no, another purpose's party or the level gap); then, for the voice only, the free plan's choice (a
// share first, then the next place, the far move, the service stop). O(1)
inline WishNow WishOf(WishInput const& input)
{
    switch (input.top)
    {
        case Want::Errand:
            return {WishKind::Errand, 0, input.urgency};
        case Want::ClassQuest:
            return {WishKind::ClassQuest, 0, input.urgency};
        case Want::Hearth:
            return {WishKind::Hearth, 0, input.urgency};
        case Want::Offer:
            return {WishKind::Offer, 0, 0};
        default:
            break;
    }
    if (!input.stays)
        return {WishKind::StayNo, 0, 0};
    if (input.top == Want::Purpose || input.levelApart)
        return {WishKind::Activity, 0, 0};
    if (!input.voice)
        return {};
    FreePlan const& free = input.free;
    if (free.share)
        return {WishKind::Share, free.shareQuest, 0};
    if (free.nextPlace)
        return {WishKind::NextPlace, free.nextNode, 0};
    if (free.farMove)
        return {WishKind::FarMove, free.farZone, 0};
    if (free.serviceStop)
        return {WishKind::ServiceStop, 0, 0};
    return {};
}

// One member says a group's choice for the group (plan 3.5): the one whose share gains most by it, ties by the lower
// guid; 0: none
struct Seat
{
    uint32_t guid = 0;
    float gain = 0.0f;
};

inline uint32_t Voice(std::vector<Seat> const& seats)
{
    uint32_t voice = 0;
    float best = 0.0f;
    for (Seat const& seat : seats)
    {
        if (!seat.guid || !(seat.gain == seat.gain))
            continue;
        if (!voice || seat.gain > best || (seat.gain == best && seat.guid < voice))
        {
            voice = seat.guid;
            best = seat.gain;
        }
    }
    return voice;
}

// GR.9: the grace (about a minute) and the hold (about ten) are tuning values; a scenario overlay sets seconds. The
// hold is at least the grace, so a wish said again after a hold has had its grace
struct Clocks
{
    uint32_t graceSeconds = 60;
    uint32_t holdSeconds = 600;
    uint32_t raiseSeconds = 120;  // GC6 (GR.24): a dead company bot's wait for a resurrection
};
constexpr uint32_t GRACE_SECONDS_MIN = 5;
constexpr uint32_t GRACE_SECONDS_MAX = 600;
constexpr uint32_t HOLD_SECONDS_MIN = 10;
constexpr uint32_t HOLD_SECONDS_MAX = 7200;
constexpr uint32_t RAISE_SECONDS_MIN = 5;
constexpr uint32_t RAISE_SECONDS_MAX = 3600;

inline Clocks Bounded(Clocks clocks)
{
    clocks.graceSeconds = std::clamp(clocks.graceSeconds, GRACE_SECONDS_MIN, GRACE_SECONDS_MAX);
    clocks.holdSeconds =
        std::clamp(clocks.holdSeconds, std::max(HOLD_SECONDS_MIN, clocks.graceSeconds), HOLD_SECONDS_MAX);
    clocks.raiseSeconds = std::clamp(clocks.raiseSeconds, RAISE_SECONDS_MIN, RAISE_SECONDS_MAX);
    return clocks;
}

// Groups-2 GR17 (GR.10): the acquaintance score (FriendMgr::Knows) from which a bot knows a person; below it the person
// is a stranger, above it knowing raises a join's worth (CompanyJoinRules.h). A tuning value (Playerbots.Company.*)
struct Knowing
{
    uint32_t knowScore = 60;
};
constexpr uint32_t KNOW_SCORE_MIN = 1;
constexpr uint32_t KNOW_SCORE_MAX = 1000000;

// Said, held (on the person's wish_hold), going (after the grace or on wish_go), done (its act ended, the person
// dismissed the member) or lapsed (its reason is gone: silently; a group's choice nobody answered within a hold)
enum class WishState : uint8_t
{
    None,
    Said,
    Held,
    Going,
    Done,
    Lapsed
};
constexpr std::array<char const*, 6> WISH_STATE_WORDS = {"none", "said", "held", "going", "done", "lapsed"};

inline char const* WishStateWord(WishState state)
{
    auto const index = static_cast<size_t>(state);
    return index < WISH_STATE_WORDS.size() ? WISH_STATE_WORDS[index] : "none";
}

// What the person heard of one kind of wish: its last say, the highest urgency it was said or held at since, and the
// person's last hold. A kind is said at most once per hold, whatever wish came between
struct Heard
{
    bool said = false;
    uint32_t saidAt = 0;
    uint8_t heard = 0;
    bool holding = false;
    uint32_t heldAt = 0;
    bool blockingHeld = false;  // held once at blocking urgency in this episode (until done): an own need only once
    uint32_t target = 0;        // what was said last (AsksPerson: its occasion)
};

// A member's wish record (the board's entry; not stored: rebuilt from the plan). Times in ms of the caller's clock
struct Wish
{
    WishKind kind = WishKind::None;
    uint32_t target = 0;
    uint8_t urgency = 0;
    WishState state = WishState::None;
    uint32_t since = 0;  // entered its state
    std::array<Heard, static_cast<size_t>(WishKind::Count)> heardOf{};
};

// Groups-3 GC20: goes on the person's word only (Step): a group's choice that was said, and a dungeon party's question
// that the person holds, for that hold has no end of its own
inline bool WaitsForWord(Wish const& wish)
{
    return (wish.state == WishState::Said && ClassOf(wish.kind) == WishClass::GroupChoice) ||
           (wish.state == WishState::Held && AsksPerson(wish.kind));
}

// The person's word on a member's wish: wish_hold, wish_go, leave_group (a dismissal)
enum class Word : uint8_t
{
    None,
    Hold,
    Go,
    Dismiss
};

struct Tick
{
    uint32_t now = 0;
    Word word = Word::None;
    WishNow current;     // WishOf at this plan
    bool acted = false;  // going: its act ended (the errand done and back with the person, the leave, the share)
};

struct Stepped
{
    Wish wish;
    bool say = false;  // the wish is said now (a starter: GR16)
};

namespace Detail
{
inline bool Open(WishState state)
{
    return state == WishState::Said || state == WishState::Held || state == WishState::Going;
}

inline bool Same(Wish const& wish, WishNow const& now)
{
    return now.kind != WishKind::None && wish.kind == now.kind && wish.target == now.target;
}

inline void Enter(Wish& wish, WishState state, uint32_t now)
{
    wish.state = state;
    wish.since = now;
}

inline Heard& HeardOf(Wish& wish) { return wish.heardOf[static_cast<size_t>(wish.kind)]; }

inline void Say(Stepped& out, uint32_t now)
{
    Wish& wish = out.wish;
    Enter(wish, WishState::Said, now);
    Heard& heard = HeardOf(wish);
    heard.said = true;
    heard.saidAt = now;
    heard.heard = wish.urgency;
    heard.target = wish.target;
    heard.holding = false;
    out.say = true;
}

// Its act happened or the person dismissed the member: the episode's holds end with it
inline void Finish(Wish& wish, uint32_t now)
{
    Enter(wish, WishState::Done, now);
    Heard& heard = HeardOf(wish);
    heard.holding = false;
    heard.blockingHeld = false;
}

// A wish arises (a new one, or one back after it ended or lapsed): held again while the person's hold of its kind
// runs, quiet while its kind was said within a hold, else said; a higher urgency than the person heard is said. A
// question to the person (AsksPerson) goes by its occasion instead of the clock
inline void Arise(Stepped& out, WishNow const& now, uint32_t at, uint32_t holdMs)
{
    Wish& wish = out.wish;
    wish.kind = now.kind;
    wish.target = now.target;
    wish.urgency = now.urgency;
    Heard& heard = HeardOf(wish);
    bool const rose = heard.said && wish.urgency > heard.heard;
    bool const asks = AsksPerson(wish.kind);
    bool const asked = asks && heard.said && heard.target == wish.target;
    bool const holdRuns = heard.holding && (asks ? asked : at - heard.heldAt < holdMs);
    bool const recent = asks ? asked : heard.said && at - heard.saidAt < holdMs;
    if (rose || (!holdRuns && !recent))
    {
        Say(out, at);
        return;
    }
    Enter(wish, holdRuns ? WishState::Held : WishState::Said, at);
}
}  // namespace Detail

// One step of a member's wish at a plan or a word (plan 3.5): said -> going after the grace (an own need, a leave),
// held on wish_hold until the hold has passed (then said again; a blocking own need goes) or its urgency rose a step
// (said again), going at once on wish_go, lapsed silently when its reason is gone; a group's choice reaches going only
// on wish_go and lapses unanswered after a hold; going ends done at its act's end or its reason's; a dismissal ends
// every wish. A blocking own need is held at most once per episode. A question to the person (AsksPerson) waits, said
// or held, until its word or until its reason is gone. O(1)
inline Stepped Step(Wish const& wish, Tick const& tick, Clocks const& clocks)
{
    Clocks const bounded = Bounded(clocks);
    uint32_t const graceMs = bounded.graceSeconds * 1000;
    uint32_t const holdMs = bounded.holdSeconds * 1000;
    uint32_t const now = tick.now;
    Stepped out{wish, false};
    Wish& next = out.wish;
    bool const arises = tick.current.kind != WishKind::None && tick.word != Word::Dismiss;
    if (!Detail::Open(next.state))
    {
        if (arises)
            Detail::Arise(out, tick.current, now, holdMs);
        return out;
    }
    bool const same = Detail::Same(next, tick.current);
    if (next.state == WishState::Going)
    {
        if (tick.word == Word::Dismiss || tick.acted || !same)
        {
            Detail::Finish(next, now);
            if (arises && !same)
                Detail::Arise(out, tick.current, now, holdMs);
        }
        return out;
    }
    if (tick.word == Word::Dismiss)
    {
        Detail::Finish(next, now);
        return out;
    }
    if (!same)
    {
        Detail::Enter(next, WishState::Lapsed, now);
        if (arises)
            Detail::Arise(out, tick.current, now, holdMs);
        return out;
    }
    next.urgency = tick.current.urgency;
    Heard& heard = Detail::HeardOf(next);
    WishClass const cls = ClassOf(next.kind);
    bool const blocking = cls == WishClass::OwnNeed && next.urgency >= URGENCY_BLOCKING;
    if (tick.word == Word::Go)
    {
        Detail::Enter(next, WishState::Going, now);
        return out;
    }
    if (tick.word == Word::Hold && !(blocking && heard.blockingHeld))
    {
        heard.holding = true;
        heard.heldAt = now;
        heard.heard = std::max(heard.heard, next.urgency);
        heard.blockingHeld = heard.blockingHeld || blocking;
        Detail::Enter(next, WishState::Held, now);
        return out;
    }
    if (next.state == WishState::Held)
    {
        if (next.urgency > heard.heard)
        {
            Detail::Say(out, now);
            return out;
        }
        if (AsksPerson(next.kind) || (heard.holding && now - heard.heldAt < holdMs))
            return out;
        heard.holding = false;
        if (blocking)
            Detail::Enter(next, WishState::Going, now);
        else
            Detail::Say(out, now);
        return out;
    }
    if (cls == WishClass::GroupChoice)
    {
        if (!AsksPerson(next.kind) && now - next.since >= holdMs)
            Detail::Enter(next, WishState::Lapsed, now);
        return out;
    }
    if (now - next.since >= graceMs)
        Detail::Enter(next, WishState::Going, now);
    return out;
}

// The goal model lets an own need pass the company gate once its wish is going (as a pressing need passes a questing
// group)
inline bool Passes(Wish const& wish)
{
    return ClassOf(wish.kind) == WishClass::OwnNeed && wish.state == WishState::Going;
}

// A leave whose wish is going is the member's leave (GroupLeave wish)
inline bool Leaves(Wish const& wish)
{
    return ClassOf(wish.kind) == WishClass::Leaving && wish.state == WishState::Going;
}
}  // namespace CompanyRules

#endif
