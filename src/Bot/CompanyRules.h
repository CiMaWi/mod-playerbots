/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_COMPANYRULES_H
#define _PLAYERBOT_COMPANYRULES_H

#include <algorithm>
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

// Whether a purpose's end asks Step for the group that lives on (GroupPurposeMgr::EndPurpose): `returned`, the purpose
// went back to questing (a dungeon's run end, an elite request's: QuestOn); else one that ended without its release,
// but not the company's own end nor the replace that makes one. A release takes the members out
inline bool AsksAfterEnd(bool returned, bool release, Kind ended, EndReason reason)
{
    if (returned)
        return true;

    return !release && ended != Kind::Company && reason != EndReason::Replaced;
}

// Whether a bot takes a master at all (the accept, a real player's login beside it): never a random bot
inline bool TakesMaster(Who bot) { return bot != Who::RandomBot; }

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
// company). Account alts and self bots keep upstream's master test
inline bool WaitsForRaise(Who bot, bool masterIsPerson, Roster const& roster)
{
    if (masterIsPerson)
        return true;

    return bot == Who::RandomBot && Holds(roster, Who::Person);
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
}  // namespace CompanyRules

#endif
