/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the user's group (src/Bot/CompanyRules.h, groups-2 GR11, plan section 3.2, decision GR.6): the
// purpose kind Company and its stored record; who makes a company; the set, replace and end over any order of joins,
// leaves, disbands and purpose ends (a property run over seeded sequences), the replaced purpose kept as its aim, a
// dungeon never replaced; the bot seats; the master, the command level and the lead; bot-only rosters move nothing.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "CompanyJoinRules.h"
#include "CompanyRules.h"
#include "CompanyWishes.h"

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

using namespace CompanyRules;
using GroupPurposeRules::Book;
using GroupPurposeRules::ParseKind;
using GroupPurposeRules::State;
using GroupPurposeRules::ValidKind;

constexpr uint32_t GROUP = 77;
constexpr uint32_t ELITE_QUEST = 1234;

Purpose Held(Kind kind, uint32_t asker, uint32_t target = 0, Kind origin = Kind::Meet)
{
    Purpose purpose;
    purpose.asker = asker;
    purpose.group = GROUP;
    purpose.kind = kind;
    purpose.target = target;
    purpose.origin = origin;
    purpose.state = State::Ready;
    return purpose;
}

bool SameAim(Aim const& a, Aim const& b) { return a.kind == b.kind && a.target == b.target; }

// The property's own oracle, independent of the rules under test: a person and a random bot share the roster
bool Shares(Roster const& roster)
{
    return std::any_of(roster.begin(), roster.end(), [](Member const& m) { return m.who == Who::Person; }) &&
           std::any_of(roster.begin(), roster.end(), [](Member const& m) { return m.who == Who::RandomBot; });
}

uint32_t FirstOf(Roster const& roster)
{
    auto const person =
        std::find_if(roster.begin(), roster.end(), [](Member const& m) { return m.who == Who::Person; });
    return person == roster.end() ? 0 : person->guid;
}

// The kind, its words, its rules beside the other kinds, and its stored record (Load calls Admit and deletes a refused
// row: every company this build makes must load)
void KindRules()
{
    Check(static_cast<uint8_t>(Kind::Company) == 4 && KindWord(Kind::Company) == "company" &&
              ParseKind("company") == Kind::Company && ValidKind(4) && ValidKind(5) && !ValidKind(6),
          "the kind company is 4, word company");
    Check(static_cast<uint8_t>(EndReason::PersonLeft) == 8 && EndWord(EndReason::PersonLeft) == "person_left" &&
              static_cast<uint8_t>(EndReason::Replaced) == 9 && EndWord(EndReason::Replaced) == "replaced",
          "the end words person_left (8) and replaced (9)");
    Check(!GroupPurposeRules::Assembles(Kind::Company) && !GroupPurposeRules::HasDeadline(Kind::Company) &&
              GroupPurposeRules::InitialState(GROUP, Kind::Company) == State::Ready,
          "a company is set for a party that exists, Ready at once, without a deadline");
    Check(GroupPurposeRules::MembersPlayFree(Kind::Company), "a company's members play free, as a questing group's");
    Check(!GroupPurposeRules::QuestingParty(Kind::Company) &&
              GroupPurposeRules::AfterReady(Kind::Company) == Kind::Company,
          "a company is no questing party (the board does not plan it)");
    Check(!GroupPurposeRules::ReopensAs(Kind::Company, Kind::EliteQuest) &&
              GroupPurposeRules::ReopensAs(Kind::Company, Kind::Dungeon) &&
              !GroupPurposeRules::ReopensAs(Kind::Questing, Kind::Company),
          "no purpose reopens as a company, and a company only as a dungeon (groups-3 GC8)");
    Check(GroupPurposeRules::DisbandReason(Kind::Company) == EndReason::Cancelled, "a disbanded company is cancelled");

    for (Aim const aim : {Aim{}, Aim{Kind::Questing, 0}, Aim{Kind::EliteQuest, ELITE_QUEST}})
    {
        Purpose const company = MakeCompany(1, GROUP, aim);
        Book book;
        bool const shaped = company.asker == 1 && company.group == GROUP && company.kind == Kind::Company &&
                            company.state == State::Ready && company.deadline == 0 && company.origin == aim.kind &&
                            company.target == aim.target;
        Check(shaped && book.Admit(company) == Book::Result::Ok && book.ByGroup(GROUP) &&
                  book.ByGroup(GROUP)->kind == Kind::Company,
              "a stored company with aim " + std::string(KindWord(aim.kind)) + " loads");
        // The aim is what the company serves, not a kind it returns to: its end ends it
        Check(GroupPurposeRules::ReturnsAs(company) == Kind::Company && !book.Return(1),
              "a company with aim " + std::string(KindWord(aim.kind)) + " never goes on as its aim");
    }

    Purpose badOrigin = MakeCompany(1, GROUP, Aim{Kind::Questing, 0});
    badOrigin.origin = Kind::Dungeon;
    Purpose ownOrigin = badOrigin;
    ownOrigin.origin = Kind::Company;
    Purpose noGroup = MakeCompany(1, 0, Aim{});
    noGroup.state = State::Ready;
    Purpose assembling = MakeCompany(1, GROUP, Aim{});
    assembling.state = State::Assembling;
    Purpose timed = MakeCompany(1, GROUP, Aim{});
    timed.deadline = 100;
    Book book;
    Check(book.Admit(badOrigin) == Book::Result::Invalid && book.Admit(ownOrigin) == Book::Result::Invalid &&
              book.Admit(noGroup) == Book::Result::Invalid && book.Admit(assembling) == Book::Result::Invalid &&
              book.Admit(timed) == Book::Result::NoDeadline && book.All().empty(),
          "a company row with a dungeon or company aim, no group, not Ready or a deadline is refused");
}

void WhoRules()
{
    Member const person{1, Who::Person, false};
    Member const random{3, Who::RandomBot, false};
    Member const self{6, Who::SelfBot, false};
    Member const alt{7, Who::AccountBot, false};
    Check(IsCompany({person, random}) && IsCompany({alt, person, self, random}) && IsCompany({random, person}),
          "a person and a random bot make a company");
    Check(!IsCompany({person, self}) && !IsCompany({person, alt}) && !IsCompany({person, Member{2, Who::Person}}) &&
              !IsCompany({person}) && !IsCompany({}),
          "a person with their own bots or other persons makes no company");
    Check(!IsCompany({random, Member{4, Who::RandomBot}}) && !IsCompany({self, random}) && !IsCompany({alt, random}),
          "bots alone make no company (a self bot is no person)");

    Roster fourBots = {person};
    for (uint32_t guid = 3; guid < 7; ++guid)
        fourBots.push_back({guid, Who::RandomBot, false});
    Roster threeBots(fourBots.begin(), fourBots.end() - 1);
    Check(BotSeats(fourBots) == 4 && fourBots.size() == 5 && Full(fourBots),
          "a person and four bots: four seats, full");
    Check(BotSeats(threeBots) == 3 && !Full(threeBots), "a person and three bots: room for one more");
    Check(BotSeats({person, Member{2, Who::Person}, random, self, alt}) == 3,
          "the seats count bots of every kind, never persons");
    Roster botsOnly(fourBots.begin() + 1, fourBots.end());
    Check(BotSeats(botsOnly) == 4 && Full(botsOnly), "four bots alone are full as before");
}

void MasterRules()
{
    Member const person{1, Who::Person, false};
    Member const leadPerson{1, Who::Person, true};
    Member const leadRandom{3, Who::RandomBot, true};
    Member const random{4, Who::RandomBot, false};
    Member const self{6, Who::SelfBot, false};
    Member const leadSelf{6, Who::SelfBot, true};
    Member const alt{7, Who::AccountBot, false};
    std::vector<Roster> const rosters = {{leadPerson, random},
                                         {leadRandom, person},
                                         {leadSelf, random},
                                         {leadRandom, self, random},
                                         {leadRandom, random}};
    bool none = true;
    for (Roster const& roster : rosters)
        for (Member const& member : roster)
            if (member.who == Who::RandomBot)
                none = none && MasterFor(Who::RandomBot, member.guid, roster) == 0;
    Check(none, "a random bot has no master in any group");

    for (Who const own : {Who::AccountBot, Who::SelfBot})
    {
        std::string const name = own == Who::AccountBot ? "an alt" : "a self bot";
        Member const bot{9, own, false};
        Check(MasterFor(own, 9, {leadPerson, bot}) == 1 && MasterFor(own, 9, {leadSelf, bot}) == 6,
              name + " takes the leading person or self bot as master");
        Check(MasterFor(own, 9, {leadRandom, bot, person}) == 1 && MasterFor(own, 9, {leadRandom, self, bot}) == 6 &&
                  MasterFor(own, 9, {leadRandom, alt, bot, person}) == 1,
              name + " under a bot leader takes the first person or self bot");
        Check(MasterFor(own, 9, {leadRandom, bot, random}) == 0, name + " among bots only has no master");
    }
}

// GC5 (GR.23): who stands with a person, by its master and its group's purpose
void StandRules()
{
    Check(StandsWithPerson(false, Kind::Company), "a random bot in a company stands with a person");
    Check(!StandsWithPerson(false, Kind::Questing), "a random bot in a bot group does not");
    Check(!StandsWithPerson(false, std::nullopt), "a lone random bot does not");
    Check(StandsWithPerson(true, std::nullopt), "an alt with a person as its master does");
    Check(!StandsWithPerson(false, std::nullopt), "an alt with no master does not");
}

void CommandRules()
{
    Check(CommandLevel(Who::RandomBot, false) == Level::Talk, "a random bot only talks to a non-GM");
    Check(CommandLevel(Who::RandomBot, true) == Level::AllowAll &&
              CommandLevel(Who::AccountBot, true) == Level::AllowAll &&
              CommandLevel(Who::SelfBot, true) == Level::AllowAll,
          "a GM's every command reaches every bot");
    Check(!CommandLevel(Who::AccountBot, false) && !CommandLevel(Who::SelfBot, false),
          "alts and self bots keep upstream's level");
    Check(static_cast<uint8_t>(Level::Talk) == 1 && static_cast<uint8_t>(Level::AllowAll) == 3,
          "the levels keep PlayerbotSecurityLevel's numbers");
}

void LeadRules()
{
    Member const a{1, Who::Person, false};
    Member const b{2, Who::Person, false};
    Member const leadA{1, Who::Person, true};
    Member const leadRandom{3, Who::RandomBot, true};
    Member const random{4, Who::RandomBot, false};
    Member const leadSelf{6, Who::SelfBot, true};
    Member const leadAlt{7, Who::AccountBot, true};
    Check(LeadTo({leadRandom, a}) == 1 && LeadTo({leadSelf, a, random}) == 1,
          "a bot-led company hands the lead to its person");
    Check(LeadTo({leadRandom, b, a}) == 2 && LeadTo({leadRandom, random, a, b}) == 1,
          "two persons: the first in group order leads");
    Check(LeadTo({leadA, random}) == 0 && LeadTo({b, leadA, random}) == 0, "a person who leads keeps the lead");
    Check(LeadTo({leadRandom, random}) == 0 && LeadTo({leadAlt, a}) == 0, "no company: no hand-over");
}

// One membership change against the purpose the group holds
void StepTable()
{
    Member const a{1, Who::Person, false};
    Member const b{2, Who::Person, false};
    Member const random{3, Who::RandomBot, true};
    Member const random2{4, Who::RandomBot, false};
    Member const alt{7, Who::AccountBot, false};
    Roster const pair = {random, a};

    Outcome const set = Step(nullptr, Event::Join, pair);
    Check(set.move == Move::Set && set.owner == 1 && SameAim(set.aim, Aim{}), "a person and a random bot: set, no aim");

    Purpose const questing = Held(Kind::Questing, 3);
    Outcome const q = Step(&questing, Event::Join, pair);
    Check(q.move == Move::Replace && q.reason == EndReason::Replaced && q.owner == 1 &&
              SameAim(q.aim, Aim{Kind::Questing, 0}),
          "a questing group a person joins: replaced, aim questing");
    Purpose const elite = Held(Kind::EliteQuest, 3, ELITE_QUEST);
    Purpose const eliteReopened = Held(Kind::EliteQuest, 3, ELITE_QUEST, Kind::Questing);
    Outcome const e = Step(&elite, Event::Join, pair);
    Outcome const er = Step(&eliteReopened, Event::Join, pair);
    Check(e.move == Move::Replace && e.reason == EndReason::Replaced &&
              SameAim(e.aim, Aim{Kind::EliteQuest, ELITE_QUEST}) && er.move == Move::Replace &&
              SameAim(er.aim, Aim{Kind::EliteQuest, ELITE_QUEST}),
          "an elite quest's assembly: replaced, aim its quest");
    Purpose const meet = Held(Kind::Meet, 3);
    Outcome const m = Step(&meet, Event::Join, pair);
    Check(m.move == Move::Replace && SameAim(m.aim, Aim{}), "a meeting: replaced, no aim");

    Purpose const dungeon = Held(Kind::Dungeon, 3);
    Purpose const questDungeon = Held(Kind::Dungeon, 3, 0, Kind::Questing);
    Check(Step(&dungeon, Event::Join, pair).move == Move::None &&
              Step(&questDungeon, Event::Join, pair).move == Move::None &&
              Step(&questDungeon, Event::Leave, {random, a, random2}).move == Move::None,
          "a dungeon purpose is not replaced");
    Outcome const afterDungeon = Step(nullptr, Event::PurposeEnded, pair);
    Outcome const backQuesting = Step(&questing, Event::PurposeEnded, pair);
    Check(afterDungeon.move == Move::Set && backQuesting.move == Move::Replace &&
              SameAim(backQuesting.aim, Aim{Kind::Questing, 0}),
          "a dungeon's end beside a person sets the company");

    Purpose const company = MakeCompany(1, GROUP, Aim{Kind::Questing, 0});
    Outcome const left = Step(&company, Event::Leave, {random, random2});
    Check(left.move == Move::End && left.reason == EndReason::PersonLeft, "the last person leaves: person_left");
    Outcome const lost = Step(&company, Event::Leave, {a, alt});
    Check(lost.move == Move::End && lost.reason == EndReason::LostMember, "the last random bot leaves: lost_member");
    Outcome const gone = Step(&company, Event::Disband, {});
    Check(gone.move == Move::End && gone.reason == EndReason::Cancelled, "a disband ends the company");
    Outcome const reown = Step(&company, Event::Leave, {random, b});
    Check(reown.move == Move::Reown && reown.owner == 2, "the owner leaves, a person stays: the next person owns it");
    Check(Step(&company, Event::Join, {random, a, b}).move == Move::None &&
              Step(&company, Event::Leave, {random, a}).move == Move::None &&
              Step(&company, Event::Join, {random, a, random2}).move == Move::None,
          "a second person, a bot joining or leaving: the company stays the first person's");
}

// Bot-only rosters, and persons with only their own bots, move nothing (WS10's purposes answer as before)
void UnchangedRosters()
{
    std::vector<Who> const botKinds = {Who::RandomBot, Who::SelfBot, Who::AccountBot};
    std::vector<std::optional<Purpose>> const helds = {std::nullopt,
                                                       Held(Kind::Meet, 10),
                                                       Held(Kind::Questing, 10),
                                                       Held(Kind::EliteQuest, 10, ELITE_QUEST),
                                                       Held(Kind::Dungeon, 10),
                                                       Held(Kind::Dungeon, 10, 0, Kind::Questing)};
    std::vector<Event> const events = {Event::Join, Event::Leave, Event::Disband, Event::PurposeEnded};
    uint32_t botOnlyMoves = 0;
    uint32_t ownBotMoves = 0;
    uint32_t cases = 0;
    for (size_t size = 2; size <= 5; ++size)
    {
        size_t combos = 1;
        for (size_t i = 0; i < size; ++i)
            combos *= botKinds.size();
        for (size_t code = 0; code < combos; ++code)
        {
            Roster bots;
            Roster own = {Member{1, Who::Person, false}};
            size_t rest = code;
            for (size_t i = 0; i < size; ++i)
            {
                Who const who = botKinds[rest % botKinds.size()];
                rest /= botKinds.size();
                bots.push_back({static_cast<uint32_t>(10 + i), who, i == 0});
                own.push_back({static_cast<uint32_t>(10 + i), who == Who::RandomBot ? Who::AccountBot : who, false});
            }
            for (std::optional<Purpose> const& held : helds)
                for (Event const event : events)
                {
                    ++cases;
                    Purpose const* const now = held ? &*held : nullptr;
                    botOnlyMoves += Step(now, event, bots).move != Move::None;
                    ownBotMoves += Step(now, event, own).move != Move::None;
                }
        }
    }
    Check(cases > 0 && botOnlyMoves == 0, "every step over a bot-only roster moves nothing");
    Check(ownBotMoves == 0, "every step over persons with their own bots moves nothing");
}

// A fixed-seed generator (the selftest stays deterministic)
struct Rng
{
    uint64_t state;
    uint32_t Next(uint32_t bound)
    {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<uint32_t>(state % bound);
    }
};

// The property: over any order of joins, leaves, disbands and a dungeon's end, applied as the manager would apply the
// outcomes, a company lives exactly while a person and a random bot share the group (no dungeon beside), owned by a
// person in it (the first at its set, kept while there), carrying the purpose it replaced as its aim, and every
// company row loads
void Sequences()
{
    constexpr uint32_t POOL = 8;
    // guids 1-8: two persons, four random bots, a self bot, an alt
    Who const pool[POOL] = {Who::Person,    Who::Person,  Who::RandomBot,  Who::RandomBot,
                            Who::RandomBot, Who::SelfBot, Who::AccountBot, Who::RandomBot};
    auto const whoOf = [&pool](uint32_t guid) { return pool[guid - 1]; };

    Rng rng{0x9E3779B97F4A7C15ull};
    uint32_t exact = 0, owned = 0, aims = 0, dungeons = 0, loads = 0, disbands = 0, reasons = 0, steps = 0;
    uint32_t sets = 0, replaces = 0, personLeft = 0, lostMember = 0, cancelled = 0, reowns = 0, dungeonEnds = 0;
    for (uint32_t sequence = 0; sequence < 2000; ++sequence)
    {
        Roster roster;
        std::optional<Purpose> held;
        auto const newGroup = [&]()
        {
            roster.clear();
            held.reset();
            while (roster.size() < 2)
            {
                uint32_t const guid = 1 + rng.Next(POOL);
                if (std::none_of(roster.begin(), roster.end(), [guid](Member const& m) { return m.guid == guid; }))
                    roster.push_back({guid, whoOf(guid), roster.empty()});
            }
            // A bot-only group may hold any purpose; the first member asked for it
            if (!Shares(roster) && FirstOf(roster) == 0)
            {
                uint32_t const pick = rng.Next(6);
                if (pick == 1)
                    held = Held(Kind::Meet, roster[0].guid);
                else if (pick == 2)
                    held = Held(Kind::Questing, roster[0].guid);
                else if (pick == 3)
                    held = Held(Kind::EliteQuest, roster[0].guid, ELITE_QUEST + sequence);
                else if (pick >= 4)
                    held = Held(Kind::Dungeon, roster[0].guid, 0, pick == 5 ? Kind::Questing : Kind::Meet);
            }
        };
        newGroup();
        // The forming group's first step is its join
        Event event = Event::Join;
        bool forming = true;
        for (uint32_t turn = 0; turn < 30; ++turn)
        {
            if (!forming)
            {
                uint32_t const roll = rng.Next(12);
                if (roll < 5)
                {
                    uint32_t const guid = 1 + rng.Next(POOL);
                    bool const inside =
                        std::any_of(roster.begin(), roster.end(), [guid](Member const& m) { return m.guid == guid; });
                    // A party holds five; a person's group declines a bot past its seats (full)
                    if (inside || roster.size() >= 5 ||
                        (whoOf(guid) != Who::Person && FirstOf(roster) &&
                         std::count_if(roster.begin(), roster.end(),
                                       [](Member const& m) { return m.who != Who::Person; }) >= 4))
                        continue;
                    roster.push_back({guid, whoOf(guid), false});
                    event = Event::Join;
                }
                else if (roll < 10)
                {
                    roster.erase(roster.begin() + rng.Next(static_cast<uint32_t>(roster.size())));
                    // The core disbands a group that one member would remain in
                    event = roster.size() < 2 ? Event::Disband : Event::Leave;
                }
                else if (roll == 10 && held && held->kind == Kind::Dungeon)
                {
                    // The dungeon's run ends: a questing group's returns to questing, another's ends
                    if (held->origin == Kind::Questing)
                        held = Held(Kind::Questing, held->asker);
                    else
                        held.reset();
                    event = Event::PurposeEnded;
                    ++dungeonEnds;
                }
                else if (roll == 11)
                    event = Event::Disband;
                else
                    continue;
                if (event == Event::Disband)
                    roster.clear();
            }

            std::optional<Purpose> const before = held;
            Outcome const outcome = Step(before ? &*before : nullptr, event, roster);
            ++steps;
            bool const wasCompany = before && before->kind == Kind::Company;
            switch (outcome.move)
            {
                case Move::Set:
                case Move::Replace:
                    held = MakeCompany(outcome.owner, GROUP, outcome.aim);
                    sets += outcome.move == Move::Set;
                    replaces += outcome.move == Move::Replace;
                    if (before && before->kind == Kind::Dungeon)
                        ++dungeons;
                    if (outcome.owner != FirstOf(roster) ||
                        (outcome.move == Move::Replace && outcome.reason != EndReason::Replaced))
                        ++owned;
                    if (!SameAim(outcome.aim, before ? AimOf(*before) : Aim{}) ||
                        (before && before->kind == Kind::Questing && outcome.aim.kind != Kind::Questing) ||
                        (before && before->kind == Kind::EliteQuest &&
                         !SameAim(outcome.aim, Aim{Kind::EliteQuest, before->target})))
                        ++aims;
                    break;
                case Move::End:
                {
                    EndReason const expected = event == Event::Disband ? EndReason::Cancelled
                                               : !FirstOf(roster)      ? EndReason::PersonLeft
                                                                       : EndReason::LostMember;
                    if (!wasCompany || outcome.reason != expected)
                        ++reasons;
                    personLeft += outcome.reason == EndReason::PersonLeft;
                    lostMember += outcome.reason == EndReason::LostMember;
                    cancelled += outcome.reason == EndReason::Cancelled;
                    held.reset();
                    break;
                }
                case Move::Reown:
                    if (!wasCompany || outcome.owner != FirstOf(roster))
                        ++owned;
                    held->asker = outcome.owner;
                    ++reowns;
                    break;
                case Move::None:
                    break;
            }
            if (event == Event::Disband)
            {
                if (wasCompany && outcome.move != Move::End)
                    ++disbands;
                held.reset();
            }

            bool const company = held && held->kind == Kind::Company;
            bool const dungeonBeside = held && held->kind == Kind::Dungeon;
            if (company != (roster.size() >= 2 && Shares(roster) && !dungeonBeside))
                ++exact;
            if (company)
            {
                auto const owner = std::find_if(roster.begin(), roster.end(),
                                                [&held](Member const& m) { return m.guid == held->asker; });
                if (owner == roster.end() || owner->who != Who::Person)
                    ++owned;
                Book book;
                if (book.Admit(*held) != Book::Result::Ok)
                    ++loads;
            }
            forming = event == Event::Disband;
            if (forming)
                newGroup();
            event = Event::Join;
        }
    }
    std::cout << "sequences: " << steps << " steps, " << sets << " sets, " << replaces << " replaces, " << personLeft
              << " person_left, " << lostMember << " lost_member, " << cancelled << " cancelled, " << reowns
              << " reowns, " << dungeonEnds << " dungeon ends\n";
    Check(exact == 0, "a company lives exactly while a person and a random bot share the group, no dungeon beside");
    Check(owned == 0, "a company's owner is a person in it: the first at its set, kept while there");
    Check(aims == 0, "a replaced purpose becomes the company's aim");
    Check(dungeons == 0, "a dungeon purpose is never replaced");
    Check(loads == 0, "every company row loads");
    Check(disbands == 0 && reasons == 0, "a company ends at a disband, its last person's or last random bot's leave");
    Check(
        sets > 0 && replaces > 0 && personLeft > 0 && lostMember > 0 && cancelled > 0 && reowns > 0 && dungeonEnds > 0,
        "the sequences reach every move");
}

// GR12a: the manager's wiring from what the game knows of each member (WhoOf over Facts) to the move it makes and the
// release it does, on a table of the groups a person meets; each row names what the manager does
struct WiredMember
{
    uint32_t guid;
    Facts facts;
    bool leader;
};

struct WiredRow
{
    char const* name;
    std::optional<Kind> held;
    uint32_t heldAsker;
    uint32_t heldTarget;
    Event event;
    std::vector<WiredMember> after;
    Move move;
    EndReason reason;
    Kind aim;
    uint32_t owner;
    bool release;
    size_t seats;
};

Roster RosterOf(std::vector<WiredMember> const& members)
{
    Roster roster;
    for (WiredMember const& member : members)
        roster.push_back({member.guid, WhoOf(member.facts), member.leader});
    return roster;
}

void WiringTable()
{
    // online: person (a client or the test player), self bot, random bot, alt; offline: random bot, other
    Facts const person{true, true, false, false};
    Facts const selfBot{true, false, true, false};
    Facts const randomBot{true, false, false, true};
    Facts const alt{true, false, false, false};
    Facts const offRandom{false, false, false, true};
    Facts const offOther{false, false, false, false};

    Check(WhoOf(person) == Who::Person && WhoOf(selfBot) == Who::SelfBot && WhoOf(randomBot) == Who::RandomBot &&
              WhoOf(alt) == Who::AccountBot && WhoOf(offRandom) == Who::RandomBot && WhoOf(offOther) == Who::Person,
          "wiring: each member's facts name its kind (offline by account)");
    Check(!TakesMaster(Who::RandomBot) && TakesMaster(Who::SelfBot) && TakesMaster(Who::AccountBot),
          "wiring: a random bot takes no master at the accept or a login; the others do");
    Check(Followed(Who::RandomBot, 0, 1, 0) == 0, "followed: a random bot does not follow the leader of its company");
    Check(Followed(Who::RandomBot, 0, 2, 1) == 1, "followed: once asked, a random bot follows the person who asked");
    Check(Followed(Who::RandomBot, 3, 2, 1) == 3 && Followed(Who::AccountBot, 3, 2, 0) == 3,
          "followed: a master comes first");
    Check(Followed(Who::AccountBot, 0, 2, 0) == 2 && Followed(Who::SelfBot, 0, 2, 0) == 2,
          "followed: a masterless bot that takes a master follows the leader");

    std::vector<WiredRow> const rows = {
        {"a person joins a bot-led questing pair",
         Kind::Questing,
         11,
         0,
         Event::Join,
         {{11, randomBot, true}, {12, randomBot, false}, {1, person, false}},
         Move::Replace,
         EndReason::Replaced,
         Kind::Questing,
         1,
         false,
         2},
        {"the test player forms a group with a random bot",
         std::nullopt,
         0,
         0,
         Event::Join,
         {{1, person, true}, {11, randomBot, false}},
         Move::Set,
         EndReason::None,
         Kind::Meet,
         1,
         false,
         1},
        {"a person joins an elite quest's group",
         Kind::EliteQuest,
         11,
         ELITE_QUEST,
         Event::Join,
         {{11, randomBot, true}, {12, randomBot, false}, {1, person, false}},
         Move::Replace,
         EndReason::Replaced,
         Kind::EliteQuest,
         1,
         false,
         2},
        {"a person joins a dungeon party",
         Kind::Dungeon,
         11,
         0,
         Event::Join,
         {{11, randomBot, true}, {12, randomBot, false}, {1, person, false}},
         Move::None,
         EndReason::None,
         Kind::Meet,
         0,
         false,
         2},
        {"a self bot with a random bot",
         std::nullopt,
         0,
         0,
         Event::Join,
         {{5, selfBot, true}, {11, randomBot, false}},
         Move::None,
         EndReason::None,
         Kind::Meet,
         0,
         false,
         2},
        {"a person with their alt",
         std::nullopt,
         0,
         0,
         Event::Join,
         {{1, person, true}, {6, alt, false}},
         Move::None,
         EndReason::None,
         Kind::Meet,
         0,
         false,
         1},
        {"a bot leaves the company, an offline random bot stays",
         Kind::Company,
         1,
         0,
         Event::Leave,
         {{1, person, true}, {11, offRandom, false}},
         Move::None,
         EndReason::None,
         Kind::Meet,
         0,
         false,
         1},
        {"the last person leaves: the bots go",
         Kind::Company,
         1,
         0,
         Event::Leave,
         {{11, randomBot, true}, {12, randomBot, false}},
         Move::End,
         EndReason::PersonLeft,
         Kind::Meet,
         0,
         true,
         2},
        {"the last random bot leaves: the person and their alt stay",
         Kind::Company,
         1,
         0,
         Event::Leave,
         {{1, person, true}, {6, alt, false}},
         Move::End,
         EndReason::LostMember,
         Kind::Meet,
         0,
         false,
         1},
        {"the owner leaves, a logged-out person stays",
         Kind::Company,
         1,
         0,
         Event::Leave,
         {{2, offOther, true}, {11, randomBot, false}},
         Move::Reown,
         EndReason::None,
         Kind::Meet,
         2,
         false,
         1},
        {"the company's group disbands",
         Kind::Company,
         1,
         0,
         Event::Disband,
         {},
         Move::End,
         EndReason::Cancelled,
         Kind::Meet,
         0,
         false,
         0},
        {"a person joins four bots",
         Kind::Questing,
         11,
         0,
         Event::Join,
         {{11, randomBot, true},
          {12, randomBot, false},
          {13, randomBot, false},
          {14, offRandom, false},
          {1, person, false}},
         Move::Replace,
         EndReason::Replaced,
         Kind::Questing,
         1,
         false,
         4},
    };
    for (WiredRow const& row : rows)
    {
        std::optional<Purpose> held;
        if (row.held)
            held = Held(*row.held, row.heldAsker, row.heldTarget);
        Roster const roster = RosterOf(row.after);
        Outcome const outcome = Step(held ? &*held : nullptr, row.event, roster);
        bool const ownerOk = row.move == Move::Set || row.move == Move::Replace || row.move == Move::Reown
                                 ? outcome.owner == row.owner
                                 : true;
        Check(outcome.move == row.move && outcome.reason == row.reason && outcome.aim.kind == row.aim && ownerOk,
              std::string("wiring move: ") + row.name);
        Check(Releases(outcome) == row.release, std::string("wiring release: ") + row.name);
        Check(BotSeats(roster) == row.seats && Full(roster) == (row.seats >= MAX_BOTS),
              std::string("wiring seats: ") + row.name);
    }
}

// groups-2 U1 fix: the two GroupPurposeMgr/AutoReleaseSpiritAction sites that read the roster after GR12a
void AfterRules()
{
    Member const person{1, Who::Person, true};
    Member const random{11, Who::RandomBot, false};
    Member const random2{12, Who::RandomBot, true};
    Member const alt{13, Who::AccountBot, false};
    Roster const company = {person, random, alt};
    Roster const bots = {random2, random};

    uint32_t const bound = Clocks{}.raiseSeconds;
    Check(WaitsForRaise(Who::RandomBot, false, company, 0, 0, bound),
          "raise: a random bot in a person's group waits for a resurrection without a master");
    Check(!WaitsForRaise(Who::RandomBot, false, bots, 0, 0, bound) &&
              !WaitsForRaise(Who::RandomBot, false, {random2, alt}, 0, 0, bound),
          "raise: a random bot among bots releases at once, as before");
    // GC6 (GR.24): the wait ends once both the death and the group's last fight lie the bound back
    Check(bound == 120 && WaitsForRaise(Who::RandomBot, false, company, bound - 1, bound, bound) &&
              !WaitsForRaise(Who::RandomBot, false, company, bound, bound, bound) &&
              !WaitsForRaise(Who::RandomBot, true, company, bound, bound, bound),
          "raise: the wait for a raise ends at the bound");
    Check(WaitsForRaise(Who::RandomBot, false, company, 10 * bound, 0, bound) &&
              WaitsForRaise(Who::RandomBot, false, company, 10 * bound, bound - 1, bound),
          "raise: while the group's fight goes on, or just ended, the bot still waits");
    Check(WaitsForRaise(Who::AccountBot, true, company, 10 * bound, 10 * bound, bound) &&
              !WaitsForRaise(Who::AccountBot, false, company, 0, 0, bound) &&
              WaitsForRaise(Who::SelfBot, true, bots, 10 * bound, 10 * bound, bound) &&
              !WaitsForRaise(Who::SelfBot, false, company, 0, 0, bound),
          "raise: an alt or a self bot keeps upstream's master test, without a bound");

    // Groups-3 GC17: the order of a release, the bot leading its group or a mate of the leader
    struct ReleaseRow
    {
        char const* name;
        Who bot;
        bool masterIsPerson;
        Roster roster;
        uint32_t since;  // both the death and the last fight
        uint64_t guid;
        uint64_t leader;
        bool releases;  // with the one it waits beside in its dungeon
    };
    Member const leading{12, Who::RandomBot, true};
    Member const guest{1, Who::Person, false};
    Member const altLeads{13, Who::AccountBot, true};
    Roster const led = {leading, random, guest};
    std::array<ReleaseRow, 8> const releases = {{
        {"a random bot that leads its person's group waits", Who::RandomBot, false, led, 0, 12, 12, false},
        {"and releases at the bound", Who::RandomBot, false, led, bound, 12, 12, true},
        {"its mate waits as well", Who::RandomBot, false, led, 0, 11, 12, false},
        {"a leading bot among bots releases at once", Who::RandomBot, false, bots, 0, 12, 12, true},
        {"a mate among bots releases at once", Who::RandomBot, false, bots, 0, 11, 12, true},
        {"a person's own bot that leads waits", Who::AccountBot, true, {altLeads, guest}, bound, 13, 13, false},
        {"an alt without a person's master releases", Who::AccountBot, false, {altLeads, guest}, 0, 13, 13, true},
        {"a self bot that leads waits as before", Who::SelfBot, true, {{13, Who::SelfBot, true}}, bound, 13, 13, false},
    }};
    for (ReleaseRow const& row : releases)
    {
        bool const waits = WaitsForRaise(row.bot, row.masterIsPerson, row.roster, row.since, row.since, bound);
        Check(ReleasesNow(row.leader != 0, waits, true, false) == row.releases, std::string("release: ") + row.name);
    }
    Check(ReleasesNow(false, true, true, false), "release: without a leader at once");
    Check(ReleasesNow(true, true, false, true) && !ReleasesNow(true, true, false, false) &&
              !ReleasesNow(true, true, true, true),
          "release: in the world once the one it waits beside is out of sight, in a dungeon not");
    Check(WaitsBeside(11, 12, 1) == 12 && WaitsBeside(13, 13, 1) == 1 && WaitsBeside(12, 12, 0) == 0,
          "release: a leading bot waits beside its master, never beside itself");

    Check(AsksAfterEnd(true, true, Kind::Dungeon, EndReason::Done) &&
              AsksAfterEnd(true, true, Kind::EliteQuest, EndReason::Deadline),
          "after end: a purpose back to questing asks the company rule");
    Check(AsksAfterEnd(false, false, Kind::Questing, EndReason::Cancelled) &&
              !AsksAfterEnd(false, true, Kind::Dungeon, EndReason::Done) &&
              !AsksAfterEnd(false, false, Kind::Company, EndReason::LostMember) &&
              !AsksAfterEnd(false, false, Kind::Questing, EndReason::Replaced),
          "after end: an end without release asks, a release, the company's end and the replace do not");
    Purpose const questing = Held(Kind::Questing, 11);
    Outcome const back = Step(&questing, Event::PurposeEnded, {random2, random, person});
    bool const keeps = Step(&questing, Event::PurposeEnded, bots).move == Move::None;
    Check(back.move == Move::Replace && back.reason == EndReason::Replaced &&
              SameAim(back.aim, Aim{Kind::Questing, 0}) && back.owner == 1 && keeps,
          "after end: back to questing beside a person replaces it by a company, bots alone keep questing");
}

// Groups-2 GR13 (plan 3.3): the company set is the share, the way to the person and the fight at hand; every other
// option, and every number beyond the named ones, is outside
void CompanySetRules()
{
    Check(CompanySet(PlanOption::Share) && CompanySet(PlanOption::ToPerson) && CompanySet(PlanOption::FightAtHand),
          "company set: the share, the way to the person and the fight at hand are run without asking");
    std::size_t inside = 0;
    for (unsigned value = 0; value <= 255; ++value)
        inside += CompanySet(static_cast<PlanOption>(value));
    Check(!CompanySet(PlanOption::Outside) && !CompanySet(PlanOption::Count) && inside == 3,
          "company set: everything else is outside, " + std::to_string(inside) + " of 256 values inside");
}

// Groups-2 GR15 (GR.9, plan 3.5): the wish a plan gives, its class, the voice, the clocks' bounds and the record's
// fixed transitions
void WishTable()
{
    auto const of = [](Want top, uint8_t urgency = 0, bool stays = true, bool apart = false, bool voice = true)
    {
        WishInput input;
        input.top = top;
        input.urgency = urgency;
        input.stays = stays;
        input.levelApart = apart;
        input.voice = voice;
        input.free.share = true;
        input.free.shareQuest = 33;
        input.free.nextPlace = true;
        input.free.nextNode = 44;
        return WishOf(input);
    };
    WishNow const errand = of(Want::Errand, 3, false);
    Check(errand.kind == WishKind::Errand && errand.urgency == 3 && of(Want::ClassQuest).kind == WishKind::ClassQuest &&
              of(Want::Hearth, 2).kind == WishKind::Hearth,
          "wish of: an own need ranking first is the member's own, with its urgency, before a leave");
    Check(of(Want::Offer, 0, false).kind == WishKind::Offer && of(Want::Other, 0, false).kind == WishKind::StayNo &&
              of(Want::Purpose).kind == WishKind::Activity &&
              of(Want::None, 0, true, true).kind == WishKind::Activity && of(Want::Offer, 2).urgency == 0,
          "wish of: a leave from an offer first, then the stay rule's no, then another purpose or the level gap");
    WishNow const share = of(Want::Other);
    WishInput nextOnly;
    nextOnly.voice = true;
    nextOnly.free.nextPlace = true;
    nextOnly.free.nextNode = 44;
    nextOnly.free.farMove = true;
    nextOnly.free.farZone = 12;
    WishInput farOnly = nextOnly;
    farOnly.free.nextPlace = false;
    WishInput serviceOnly;
    serviceOnly.voice = true;
    serviceOnly.free.serviceStop = true;
    Check(share.kind == WishKind::Share && share.target == 33 && WishOf(nextOnly).kind == WishKind::NextPlace &&
              WishOf(nextOnly).target == 44 && WishOf(farOnly).kind == WishKind::FarMove &&
              WishOf(farOnly).target == 12 && WishOf(serviceOnly).kind == WishKind::ServiceStop,
          "wish of: the voice's group choice from the free plan: a share, the next place, the far move, the service");
    Check(of(Want::Other, 0, true, false, false).kind == WishKind::None && WishOf(WishInput{}).kind == WishKind::None,
          "wish of: a member that is not the voice has no group's choice; nothing outside, no wish");
    std::size_t classed = 0;
    for (size_t kind = 1; kind < static_cast<size_t>(WishKind::Count); ++kind)
        classed += ClassOf(static_cast<WishKind>(kind)) != WishClass::None &&
                   std::string(WishKindWord(static_cast<WishKind>(kind))) != "none";
    Check(classed + 1 == static_cast<size_t>(WishKind::Count) && ClassOf(WishKind::None) == WishClass::None &&
              ClassOf(WishKind::Share) == WishClass::GroupChoice && ClassOf(WishKind::StayNo) == WishClass::Leaving,
          "wish kinds: every kind has a class and a word");

    Check(Voice({{9, 2.0f}, {4, 5.0f}, {7, 5.0f}}) == 4 && Voice({{9, 1.0f}}) == 9 && Voice({}) == 0 &&
              Voice({{0, 9.0f}, {3, 0.5f}}) == 3,
          "voice: the member whose share gains most says the group's choice, ties by the lower guid");

    Clocks const low = Bounded({1, 1});
    Clocks const high = Bounded({100000, 100000});
    Clocks const under = Bounded({120, 30});
    Check(Bounded({60, 600, 1}).raiseSeconds == RAISE_SECONDS_MIN &&
              Bounded({60, 600, 100000}).raiseSeconds == RAISE_SECONDS_MAX && Bounded({}).raiseSeconds == 120,
          "clocks: the raise bound, bounded, two minutes by default");
    Check(low.graceSeconds == GRACE_SECONDS_MIN && low.holdSeconds == HOLD_SECONDS_MIN &&
              high.graceSeconds == GRACE_SECONDS_MAX && high.holdSeconds == HOLD_SECONDS_MAX &&
              under.holdSeconds == 120 && Bounded({}).graceSeconds == 60 && Bounded({}).holdSeconds == 600,
          "clocks: bounded, the hold at least the grace; a minute and ten minutes by default");

    Clocks const clocks{10, 30};
    WishNow const need{WishKind::Errand, 0, 2};
    auto const at = [](uint32_t now, WishNow current, Word word = Word::None, bool acted = false)
    { return Tick{now, word, current, acted}; };
    Stepped const said = Step(Wish{}, at(0, need), clocks);
    Stepped const waits = Step(said.wish, at(9999, need), clocks);
    Stepped const goes = Step(waits.wish, at(10000, need), clocks);
    Check(said.say && said.wish.state == WishState::Said && !waits.say && waits.wish.state == WishState::Said &&
              goes.wish.state == WishState::Going && Passes(goes.wish) && !Passes(said.wish) && !Leaves(goes.wish),
          "step: an own need is said, waits the grace, then goes; going it passes the gate");
    Stepped const held = Step(said.wish, at(5000, need, Word::Hold), clocks);
    Stepped const stillHeld = Step(held.wish, at(34999, need), clocks);
    Stepped const again = Step(stillHeld.wish, at(35000, need), clocks);
    Check(held.wish.state == WishState::Held && !held.say && stillHeld.wish.state == WishState::Held &&
              again.wish.state == WishState::Said && again.say,
          "step: a hold keeps it until the hold has passed, then it is said again");
    Stepped const rose = Step(held.wish, at(6000, {WishKind::Errand, 0, 3}), clocks);
    Stepped const blockHeld = Step(rose.wish, at(7000, {WishKind::Errand, 0, 3}, Word::Hold), clocks);
    Stepped const blockGoes = Step(blockHeld.wish, at(37000, {WishKind::Errand, 0, 3}), clocks);
    Check(rose.say && rose.wish.state == WishState::Said && blockHeld.wish.state == WishState::Held &&
              blockGoes.wish.state == WishState::Going && !blockGoes.say,
          "step: a rise of urgency says it again; a blocking need held once goes when the hold has passed");
    WishNow const suggest{WishKind::Share, 33, 0};
    Stepped const offered = Step(Wish{}, at(0, suggest), clocks);
    Stepped const unanswered = Step(offered.wish, at(29999, suggest), clocks);
    Stepped const lapses = Step(unanswered.wish, at(30000, suggest), clocks);
    Stepped const goNow = Step(offered.wish, at(100, suggest, Word::Go), clocks);
    Check(
        offered.say && unanswered.wish.state == WishState::Said && lapses.wish.state == WishState::Lapsed &&
            goNow.wish.state == WishState::Going && !Passes(goNow.wish),
        "step: a group's choice waits for the person's word, goes at once on wish_go, lapses unanswered after a hold");
    Check(WaitsForWord(offered.wish) && !WaitsForWord(goNow.wish) && !WaitsForWord(lapses.wish) &&
              !WaitsForWord(rose.wish) && !WaitsForWord(Wish{}),
          "waits for the word: a group's choice while it is said, no need of its own and none that goes");
    WishNow const start{WishKind::StartRun, 1, 0};
    Stepped const startHeld = Step(Step(Wish{}, at(0, start), clocks).wish, at(100, start, Word::Hold), clocks);
    Check(startHeld.wish.state == WishState::Held && WaitsForWord(startHeld.wish) && !WaitsForWord(held.wish) &&
              !WaitsForWord(Step(offered.wish, at(100, suggest, Word::Hold), clocks).wish),
          "waits for the word: a held question of a dungeon party too, which has no end of its own");
    WishNow const leave{WishKind::StayNo, 0, 0};
    Stepped const leaveSaid = Step(Wish{}, at(0, leave), clocks);
    Stepped const leaving = Step(leaveSaid.wish, at(10000, leave), clocks);
    Stepped const gone = Step(said.wish, at(100, {}), clocks);
    Stepped const dismissed = Step(said.wish, at(100, need, Word::Dismiss), clocks);
    Stepped const back = Step(goes.wish, at(20000, need, Word::None, true), clocks);
    Check(Leaves(leaving.wish) && !Leaves(leaveSaid.wish) && gone.wish.state == WishState::Lapsed && !gone.say &&
              dismissed.wish.state == WishState::Done && back.wish.state == WishState::Done,
          "step: a leave going is the leave; a wish whose reason is gone lapses silently; dismissed or acted, done");
}

// GR15: the property search's verdict over one step function: the first broken invariant (empty: none) and how often
// each transition happened
struct WishRun
{
    std::string broken;
    uint32_t says = 0, quiet = 0, holds = 0, resaid = 0, rose = 0, graceGoes = 0, wordGoes = 0, blockingGoes = 0;
    uint32_t acted = 0, dismissed = 0, lapsed = 0, unanswered = 0, steps = 0;
};

using StepFn = Stepped (*)(Wish const&, Tick const&, Clocks const&);

// Generated sequences of plans, words and time against the invariants, with an oracle of its own: a group's choice
// never starts without wish_go; every wish leaves each state within its bound (said: the grace, a group's choice a
// hold; held: the hold; going: at its act's end, its reason's end or a dismissal); a kind said again within a hold of
// its last say or hold only at a higher urgency than the person heard; an own need or a leave goes only after it was
// said (the grace passed or wish_go); a blocking own need sits held at most one hold (one step's overshoot)
WishRun SearchWishes(StepFn step, uint64_t seed, uint32_t sequences)
{
    constexpr size_t KINDS = static_cast<size_t>(WishKind::Count);
    WishNow const pool[] = {{WishKind::Errand, 0, 1},      {WishKind::ClassQuest, 0, 1}, {WishKind::Hearth, 0, 2},
                            {WishKind::StayNo, 0, 0},      {WishKind::Offer, 0, 0},      {WishKind::Share, 31, 0},
                            {WishKind::Share, 32, 0},      {WishKind::NextPlace, 7, 0},  {WishKind::FarMove, 12, 0},
                            {WishKind::ServiceStop, 0, 0}, {WishKind::StartRun, 1, 0},   {WishKind::StartRun, 2, 0},
                            {WishKind::LeaveDungeon, 1, 0}};
    constexpr uint32_t POOL = sizeof(pool) / sizeof(pool[0]);
    WishRun run;
    Rng rng{seed};
    for (uint32_t sequence = 0; sequence < sequences && run.broken.empty(); ++sequence)
    {
        uint32_t const graces[] = {5, 10, 60};
        uint32_t const holds[] = {10, 30, 600};
        Clocks const clocks = Bounded({graces[rng.Next(3)], holds[rng.Next(3)]});
        uint32_t const grace = clocks.graceSeconds * 1000;
        uint32_t const hold = clocks.holdSeconds * 1000;
        struct Memory
        {
            bool said = false;
            uint32_t saidAt = 0;
            uint8_t heard = 0;
            bool holding = false;
            uint32_t heldAt = 0;
            bool blockingHeld = false;
            uint32_t blockingHeldMs = 0;
            uint32_t target = 0;
        };
        std::array<Memory, KINDS> memory{};
        Wish wish;
        WishNow current = pool[rng.Next(POOL)];
        uint32_t now = 1000;
        uint32_t dtMax = 0;
        for (uint32_t i = 0; i < 80 && run.broken.empty(); ++i)
        {
            uint32_t const roll = rng.Next(100);
            uint32_t const dt = roll < 50 ? rng.Next(2000) : (roll < 90 ? rng.Next(grace + 1) : rng.Next(2 * hold));
            now += dt;
            dtMax = std::max(dtMax, dt);
            uint32_t const change = rng.Next(100);
            if (change < 8)
                current = {};
            else if (change < 20)
                current = pool[rng.Next(POOL)];
            if (current.kind != WishKind::None && ClassOf(current.kind) == WishClass::OwnNeed && rng.Next(4) == 0)
                current.urgency = static_cast<uint8_t>(std::clamp<int>(current.urgency + (rng.Next(2) ? 1 : -1), 1, 3));
            uint32_t const pick = rng.Next(100);
            Word const word =
                pick < 12 ? Word::Hold : (pick < 18 ? Word::Go : (pick < 20 ? Word::Dismiss : Word::None));
            bool const acted = wish.state == WishState::Going && rng.Next(100) < 25;
            Tick const tick{now, word, current, acted};
            Wish const before = wish;
            Stepped const out = step(before, tick, clocks);
            Wish const& after = out.wish;
            ++run.steps;
            WishClass const cls = ClassOf(after.kind);
            size_t const kind = static_cast<size_t>(after.kind);
            Memory& mind = memory[kind < KINDS ? kind : 0];
            bool const sameBefore = before.kind == after.kind && before.target == after.target;
            bool const reasonHeld = current.kind == before.kind && current.target == before.target;
            bool const entered = !sameBefore || before.state != after.state;
            bool const blocking = cls == WishClass::OwnNeed && after.urgency >= URGENCY_BLOCKING;
            // Groups-3 GC13: a question to the person knows no clock: once per occasion, open until a word or its
            // reason
            bool const asks = after.kind == WishKind::StartRun || after.kind == WishKind::LeaveDungeon;
            auto const fail = [&run, sequence, i](std::string const& what)
            { run.broken = what + " (sequence " + std::to_string(sequence) + ", step " + std::to_string(i) + ")"; };
            // Before the step: a blocking own need's time in held
            size_t const beforeKind = static_cast<size_t>(before.kind);
            if (before.state == WishState::Held && beforeKind < KINDS && ClassOf(before.kind) == WishClass::OwnNeed &&
                before.urgency >= URGENCY_BLOCKING)
                memory[beforeKind].blockingHeldMs += dt;
            // Done (every exit of a going wish, a dismissal): the episode ends and its holds with it
            bool const ended = (before.state == WishState::Going && !(sameBefore && after.state == WishState::Going)) ||
                               (after.state == WishState::Done && sameBefore && before.state != WishState::Done);
            if (ended && beforeKind < KINDS)
                memory[beforeKind] = Memory{
                    memory[beforeKind].said,  memory[beforeKind].saidAt, memory[beforeKind].heard, false, 0, false, 0,
                    memory[beforeKind].target};
            // A say: only into said, and within a hold of the kind's last say or hold only at a higher urgency
            if (out.say)
            {
                ++run.says;
                if (after.state != WishState::Said)
                    fail("a say outside said");
                uint32_t const quietFrom = mind.holding ? std::max(mind.saidAt, mind.heldAt) : mind.saidAt;
                bool const early = mind.said && (asks ? mind.target == after.target : now - quietFrom < hold);
                if (early && after.urgency <= mind.heard)
                    fail("a held or said wish said again early");
                if (early)
                    ++run.rose;
                mind.said = true;
                mind.saidAt = now;
                mind.heard = after.urgency;
                mind.holding = false;
                mind.target = after.target;
            }
            else if (after.state == WishState::Said && entered)
                ++run.quiet;
            if (before.state == WishState::Held && after.state == WishState::Said && sameBefore && out.say)
                ++run.resaid;
            // A hold the rules take: wish_hold on a said or held wish, but a blocking need's second
            if (word == Word::Hold && after.state == WishState::Held && sameBefore &&
                (before.state == WishState::Said || before.state == WishState::Held) &&
                !(blocking && mind.blockingHeld))
            {
                ++run.holds;
                mind.holding = true;
                mind.heldAt = now;
                mind.heard = std::max(mind.heard, after.urgency);
                mind.blockingHeld = mind.blockingHeld || blocking;
            }
            // Going: a group's choice only on wish_go; an own need or a leave only once said
            bool const startsGoing =
                after.state == WishState::Going && !(sameBefore && before.state == WishState::Going);
            if (startsGoing)
            {
                if (cls == WishClass::GroupChoice && word != Word::Go)
                    fail("a group's choice starts without the person's word");
                if (cls != WishClass::GroupChoice && !(mind.said && (word == Word::Go || now - mind.saidAt >= grace)))
                    fail("an own need or a leave goes unsaid or before the grace");
                if (word == Word::Go)
                    ++run.wordGoes;
                else if (before.state == WishState::Held)
                    ++run.blockingGoes;
                else
                    ++run.graceGoes;
            }
            // Every state's exit within its bound
            if (after.state == WishState::Said && cls != WishClass::GroupChoice && now - after.since >= grace)
                fail("a said wish past its grace (no exit)");
            if (asks && sameBefore && reasonHeld && word == Word::None && after.state != before.state &&
                after.state != WishState::Going && (before.state == WishState::Said || before.state == WishState::Held))
                fail("a question to the person ended by the clock");
            if (!asks && after.state == WishState::Said && cls == WishClass::GroupChoice && now - after.since >= hold)
                fail("an unanswered group's choice past its hold (no exit)");
            if (!asks && after.state == WishState::Held && !(mind.holding && now - mind.heldAt < hold))
                fail("a held wish past its hold (no exit)");
            if (before.state == WishState::Going && (acted || word == Word::Dismiss || !reasonHeld) && sameBefore &&
                after.state == WishState::Going)
                fail("a going wish past its act's end (no exit)");
            if (mind.blockingHeldMs > hold + dtMax)
                fail("a blocking own need held beyond one hold");
            if (before.state != WishState::Done && after.state == WishState::Done && sameBefore)
                ++(word == Word::Dismiss ? run.dismissed : run.acted);
            if (after.state == WishState::Lapsed && sameBefore && before.state != WishState::Lapsed)
                ++(reasonHeld ? run.unanswered : run.lapsed);
            wish = after;
        }
    }
    return run;
}

// The search's mutants: each breaks one invariant the search must find
Stepped GroupStarts(Wish const& wish, Tick const& tick, Clocks const& clocks)
{
    Stepped out = Step(wish, tick, clocks);
    if (out.wish.state == WishState::Said && ClassOf(out.wish.kind) == WishClass::GroupChoice &&
        tick.now - out.wish.since >= Bounded(clocks).graceSeconds * 1000)
        out.wish.state = WishState::Going;
    return out;
}

Stepped SaysEarly(Wish const& wish, Tick const& tick, Clocks const& clocks)
{
    Stepped out = Step(wish, tick, clocks);
    if (wish.state == WishState::Held && out.wish.state == WishState::Held && tick.word == Word::None)
    {
        out.wish.state = WishState::Said;
        out.wish.since = tick.now;
        out.say = true;
    }
    return out;
}

Stepped NeverEnds(Wish const& wish, Tick const& tick, Clocks const& clocks)
{
    Stepped out = Step(wish, tick, clocks);
    if (wish.state == WishState::Held && out.wish.kind == wish.kind && out.wish.state != WishState::Held)
        out = {wish, false};
    return out;
}

// Groups-2 U2 (the GR16 review): each member's wish on the board (src/Bot/CompanyWishes.h) over its own clock. An
// errand said and going after the grace stays going while its plan runs it, even near the person; once its plan
// gives it no more, its way back stays going away from the person and ends done within reach of it (GR.9: an
// errand ends with it coming back), and nothing is said again until a plan gives a new wish; the option that went
// passes the company gate, not a later top of the plan; a wish belongs to its company (the member's group)
void WishBoard()
{
    using CompanyWishes::Board;
    using CompanyWishes::Errand;
    using CompanyWishes::Ticked;
    Clocks const clocks{10, 30};
    WishNow const repair{WishKind::Errand, 0, 2};
    WishNow const none{};
    WishNow const classQuest{WishKind::ClassQuest, 0, 1};
    WishNow const share{WishKind::Share, 33, 0};
    Errand const mend{1, "repair"};
    Errand const elsewhere{2, "class"};
    constexpr uint64_t MEMBER = 7;
    constexpr uint32_t COMPANY = 5;
    constexpr uint32_t OTHER = 6;
    auto const same = [](Errand const& a, Errand const& b) { return a.kind == b.kind && a.reason == b.reason; };
    auto const goes = [&](Board& board)
    {
        board.NotePlan(MEMBER, COMPANY, repair, mend, false);
        Ticked const said = board.Tick(MEMBER, COMPANY, 1000, false, clocks);
        Ticked const went = board.Tick(MEMBER, COMPANY, 11000, false, clocks);
        return said.say && said.wish.state == WishState::Said && same(said.errand, mend) &&
               went.before == WishState::Said && went.wish.state == WishState::Going;
    };
    {
        Board board;
        bool const empty = !board.Any();
        Check(empty && goes(board) && board.Any() && same(board.Going(MEMBER, COMPANY), mend),
              "wish board: an errand said with its option, going after the grace, passes the company gate");
        board.NotePlan(MEMBER, COMPANY, repair, mend, true);
        Ticked const near = board.Tick(MEMBER, COMPANY, 12000, true, clocks);
        Check(near.wish.state == WishState::Going,
              "wish board: within reach of the person while its plan still runs the errand, the wish stays going");
        board.NotePlan(MEMBER, COMPANY, classQuest, elsewhere, false);  // the errand done: another top
        Check(same(board.Going(MEMBER, COMPANY), mend),
              "wish board: on its way back the errand that went passes the gate, not the plan's new top");
        Ticked const away = board.Tick(MEMBER, COMPANY, 13000, false, clocks);
        Ticked const back = board.Tick(MEMBER, COMPANY, 14000, true, clocks);
        Check(away.wish.state == WishState::Going && back.before == WishState::Going &&
                  back.wish.state == WishState::Done && !board.Going(MEMBER, COMPANY).kind,
              "wish board: the way back stays going away from the person and ends done back within reach (GR.9)");
        Ticked const next = board.Tick(MEMBER, COMPANY, 15000, true, clocks);
        Check(next.say && next.wish.kind == WishKind::ClassQuest && same(next.errand, elsewhere),
              "wish board: the plan's next wish is said after the return, with its own option");
    }
    {
        Board board;
        goes(board);
        Errand const sell{1, "sell"};
        board.NotePlan(MEMBER, COMPANY, repair, sell, false);  // the repair done, the same errand wish: the sale
        Ticked const bundle = board.Tick(MEMBER, COMPANY, 12000, true, clocks);
        Check(
            bundle.wish.state == WishState::Going && same(board.Going(MEMBER, COMPANY), sell),
            "wish board: a going errand wish goes on with the plan's next errand of the bundle, which passes the gate");
    }
    {
        Board board;
        goes(board);
        board.NotePlan(MEMBER, COMPANY, none, {}, false);  // the errand done, the plan gives no wish
        bool away = true;
        for (uint32_t at = 12000; at < 60000; at += 1000)
            away = away && board.Tick(MEMBER, COMPANY, at, false, clocks).wish.state == WishState::Going;
        Ticked const back = board.Tick(MEMBER, COMPANY, 60000, true, clocks);
        bool quiet = true;
        for (uint32_t at = 61000; at <= 180000; at += 1000)  // beyond the hold, no new plan
        {
            Ticked const later = board.Tick(MEMBER, COMPANY, at, true, clocks);
            quiet = quiet && !later.say && later.wish.state == WishState::Done;
        }
        Check(away && back.wish.state == WishState::Done && quiet && !board.Going(MEMBER, COMPANY).kind,
              "wish board: an errand back with its person stays done until a plan gives a new wish (no say, no going "
              "again)");
    }
    {
        Board board;
        board.NotePlan(MEMBER, COMPANY, repair, mend, false);
        board.Tick(MEMBER, COMPANY, 1000, false, clocks);
        bool const answered = board.Answer(MEMBER, Word::Hold);
        Ticked const held = board.Tick(MEMBER, COMPANY, 2000, false, clocks);
        Ticked const still = board.Tick(MEMBER, COMPANY, 20000, false, clocks);
        Check(answered && held.wish.state == WishState::Held && still.wish.state == WishState::Held &&
                  !board.Going(MEMBER, COMPANY).kind && !board.Answer(MEMBER + 1, Word::Go),
              "wish board: wish_hold in the grace holds the errand past it; a member with no wish refuses the word");
    }
    {
        Board board;
        board.NotePlan(MEMBER, COMPANY, share, {}, false);
        board.Tick(MEMBER, COMPANY, 1000, false, clocks);
        board.Answer(MEMBER, Word::Go);
        Ticked const went = board.Tick(MEMBER, COMPANY, 2000, false, clocks);
        bool const passes = board.Going(MEMBER, COMPANY).kind != 0;
        board.Acted(MEMBER);
        Ticked const done = board.Tick(MEMBER, COMPANY, 3000, false, clocks);
        bool quiet = true;
        for (uint32_t at = 4000; at <= 80000; at += 1000)  // beyond the hold, no new plan
        {
            Ticked const later = board.Tick(MEMBER, COMPANY, at, false, clocks);
            quiet = quiet && !later.say && later.wish.state == WishState::Done;
        }
        Check(went.wish.state == WishState::Going && !passes && done.wish.state == WishState::Done && quiet,
              "wish board: a group's choice goes on wish_go, passes no gate, ends done at its act and stays done "
              "until a plan gives it again");
    }
    {
        Board board;
        goes(board);
        Check(!board.Going(MEMBER, OTHER).kind && !board.Going(MEMBER, 0).kind,
              "wish board: outside its company (another group or none) a member's going errand passes no gate");
        board.NotePlan(MEMBER, OTHER, none, {}, false);
        Ticked const fresh = board.Tick(MEMBER, OTHER, 12000, true, clocks);
        Check(fresh.before == WishState::None && fresh.wish.state == WishState::None && !fresh.say,
              "wish board: in a new company the member starts without the old company's wish");
        board.Forget(MEMBER);
        Check(!board.Any(), "wish board: a forgotten member leaves no entry");
    }
}

void WishSearch()
{
    constexpr uint64_t SEED = 0xC0FFEE1520261222ull;
    constexpr uint32_t SEQUENCES = 4000;
    WishRun const run = SearchWishes(&Step, SEED, SEQUENCES);
    Check(run.broken.empty(), "wish search: no counterexample over " + std::to_string(run.steps) + " steps" +
                                  (run.broken.empty() ? "" : ": " + run.broken));
    std::cout << "info: wish search " << run.steps << " steps: says " << run.says << " (rose " << run.rose
              << "), quiet " << run.quiet << ", holds " << run.holds << ", said again " << run.resaid << ", goes "
              << run.graceGoes << " by grace " << run.wordGoes << " by word " << run.blockingGoes
              << " after a blocking hold, done " << run.acted << " acted " << run.dismissed << " dismissed, lapsed "
              << run.lapsed << " unanswered " << run.unanswered << "\n";
    Check(run.says && run.rose && run.quiet && run.holds && run.resaid && run.graceGoes && run.wordGoes &&
              run.blockingGoes && run.acted && run.dismissed && run.lapsed && run.unanswered,
          "wish search: every transition happened in the generated sequences");
    WishRun const starts = SearchWishes(&GroupStarts, SEED, SEQUENCES);
    WishRun const early = SearchWishes(&SaysEarly, SEED, SEQUENCES);
    WishRun const stuck = SearchWishes(&NeverEnds, SEED, SEQUENCES);
    Check(starts.broken.find("without the person's word") != std::string::npos,
          "wish search finds the mutant whose group's choice starts after the grace: " + starts.broken);
    Check(early.broken.find("said again early") != std::string::npos,
          "wish search finds the mutant that says a held wish again early: " + early.broken);
    Check(stuck.broken.find("no exit") != std::string::npos,
          "wish search finds the mutant whose held wish has no exit: " + stuck.broken);
}

// Groups-2 GR17: a person's invitation priced (CompanyJoinRules.h). The table's bot has a long own plan (ten quests'
// worth over an hour); its share with the person holds `overlap` of it
QGR::Tuning const JOIN_TUNING{};
Knowing const KNOWING{};
constexpr std::array<float, 5> OVERLAPS = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f};
constexpr std::array<uint32_t, 7> SCORES = {0, 30, 60, 100, 200, 400, 600};
constexpr uint8_t PERSON_LEVEL = 30;
constexpr int MOST_GAP = 6;
constexpr uint8_t CLASS_WARRIOR_ID = 1;
constexpr uint8_t CLASS_PRIEST_ID = 5;

Invitation Invited(float overlap, int gap, uint32_t score, Standing standing = Standing::Free)
{
    Invitation invitation;
    invitation.own = {10.0f, 60.0f, false};
    invitation.shared = {10.0f * overlap, 60.0f, false};
    invitation.level = static_cast<uint8_t>(PERSON_LEVEL + gap);
    invitation.personLevel = PERSON_LEVEL;
    invitation.party = {QGR::Seat{}};
    invitation.score = score;
    invitation.standing = standing;
    return invitation;
}

Reply ReplyOf(Invitation const& invitation) { return Price(invitation, JOIN_TUNING, KNOWING).reply; }

char Letter(Reply reply)
{
    constexpr std::array<char, static_cast<size_t>(Reply::Count)> LETTERS = {'T', 'F', 'B', 'L', 'G', 'S'};
    return LETTERS[static_cast<size_t>(reply)];
}

void JoinWords()
{
    std::vector<std::string> words;
    for (size_t i = 0; i < static_cast<size_t>(Reply::Count); ++i)
        words.push_back(ReplyWord(static_cast<Reply>(i)));
    Check(words == std::vector<std::string>{"take", "full", "busy", "level", "gain", "stranger"},
          "join words: take and GR.11's five reason words, one per refusing term");
}

void JoinInvariants()
{
    uint32_t const gapLimit = JOIN_TUNING.LevelGap;
    bool levelExact = true;
    bool levelFirst = true;
    bool overlapRaises = true;
    bool overlapTakes = true;
    bool scoreRaises = true;
    bool scoreTakes = true;
    bool strangerExact = true;
    bool topNoStranger = true;
    bool pure = true;
    bool busyAll = true;
    bool fullAll = true;
    bool pairedAbove = true;
    bool pairedSubset = true;
    bool pairedStricter = false;
    bool knownWins = false;
    for (int gap = -MOST_GAP; gap <= MOST_GAP; ++gap)
        for (size_t s = 0; s < SCORES.size(); ++s)
            for (size_t o = 0; o < OVERLAPS.size(); ++o)
            {
                Invitation const invitation = Invited(OVERLAPS[o], gap, SCORES[s]);
                Priced const priced = Price(invitation, JOIN_TUNING, KNOWING);
                Priced const again = Price(invitation, JOIN_TUNING, KNOWING);
                pure = pure && priced.reply == again.reply && priced.worth == again.worth && priced.bar == again.bar;
                bool const apart = static_cast<uint32_t>(std::abs(gap)) > gapLimit;
                levelExact = levelExact && ((priced.reply == Reply::Level) == apart);
                bool const take = priced.reply == Reply::Take;
                if (!apart && (priced.reply == Reply::Gain || priced.reply == Reply::Stranger))
                    strangerExact =
                        strangerExact && ((priced.reply == Reply::Stranger) == (SCORES[s] < KNOWING.knowScore));
                if (!apart && SCORES[s] == SCORES.back())
                    topNoStranger = topNoStranger && priced.reply != Reply::Stranger;
                if (!apart && o > 0)
                {
                    Priced const less = Price(Invited(OVERLAPS[o - 1], gap, SCORES[s]), JOIN_TUNING, KNOWING);
                    overlapRaises = overlapRaises && priced.worth > less.worth;
                    overlapTakes = overlapTakes && (less.reply != Reply::Take || take);
                }
                if (!apart && s > 0)
                {
                    Priced const lower = Price(Invited(OVERLAPS[o], gap, SCORES[s - 1]), JOIN_TUNING, KNOWING);
                    scoreRaises = scoreRaises && priced.worth >= lower.worth;
                    scoreTakes = scoreTakes && (lower.reply != Reply::Take || take);
                    if (SCORES[s] == SCORES.back() && ReplyOf(Invited(OVERLAPS[o], gap, 0)) != Reply::Take && take)
                        knownWins = true;
                }
                for (Standing const standing : {Standing::Interlude, Standing::Seated})
                {
                    Reply const busy = ReplyOf(Invited(OVERLAPS[o], gap, SCORES[s], standing));
                    busyAll = busyAll && busy == Reply::Busy;
                    levelFirst = levelFirst && busy != Reply::Level;
                    Invitation full = Invited(OVERLAPS[o], gap, SCORES[s], standing);
                    full.botSeats = MAX_BOTS;
                    fullAll = fullAll && ReplyOf(full) == Reply::Full;
                }
                Invitation full = invitation;
                full.botSeats = MAX_BOTS;
                Invitation three = invitation;
                three.botSeats = MAX_BOTS - 1;
                fullAll = fullAll && ReplyOf(full) == Reply::Full && ReplyOf(three) != Reply::Full;
                Priced const paired =
                    Price(Invited(OVERLAPS[o], gap, SCORES[s], Standing::Paired), JOIN_TUNING, KNOWING);
                if (!apart)
                {
                    bool const pairedTake = paired.reply == Reply::Take;
                    pairedAbove = pairedAbove && pairedTake == (paired.worth > invitation.own.Rate());
                    pairedSubset = pairedSubset && (!pairedTake || take);
                    pairedStricter = pairedStricter || (take && !pairedTake);
                }
            }
    Check(levelExact,
          "join: the gap -6..+6 refuses `level` exactly beyond Playerbots.QuestGroup.LevelGap, at every "
          "overlap and score");
    Check(levelFirst && busyAll, "join: a bot in an interlude or a held seat says `busy`, before the level");
    Check(fullAll, "join: four bots in the person's group give `full` before every other term; three leave room");
    Check(overlapRaises && overlapTakes,
          "join: more overlap with the person raises the worth, and a take stays a take");
    Check(scoreRaises && scoreTakes, "join: a higher score never lowers the worth, and a take stays a take");
    Check(strangerExact, "join: a refusal on worth is `stranger` exactly below the knowing threshold, else `gain`");
    Check(topNoStranger, "join: at the top score no refusal is for the score");
    Check(knownWins, "join: a bot that knows the person well takes at an overlap a stranger's invitation does not win");
    Check(pure, "join: the same invitation gives the same verdict and figures");
    Check(pairedAbove && pairedSubset && pairedStricter,
          "join: a bot in a questing pair takes only when the company ranks above its share; it takes less often");
    Check(ReplyOf(Invited(0.0f, 0, 0)) == Reply::Stranger &&
              ReplyOf(Invited(0.0f, 0, KNOWING.knowScore)) == Reply::Gain &&
              ReplyOf(Invited(0.0f, 0, SCORES.back())) == Reply::Gain,
          "join: no overlap with a long own plan: `stranger` for a stranger, `gain` for a bot that knows the person");
    Check(ReplyOf(Invited(1.0f, 0, 0)) == Reply::Take,
          "join: a stranger takes when the company pays on its own (the large gain)");

    Invitation idle = Invited(0.0f, 0, KNOWING.knowScore);
    idle.own = {};
    Invitation idleStranger = idle;
    idleStranger.score = 0;
    Invitation idleShared = idleStranger;
    idleShared.shared = {2.0f, 60.0f, false};
    Check(
        ReplyOf(idle) == Reply::Take && ReplyOf(idleStranger) == Reply::Stranger && ReplyOf(idleShared) == Reply::Take,
        "join: with nothing of its own, a bot that knows the person takes, a stranger only for shared work");

    Invitation healer = Invited(0.75f, 0, 0);
    healer.seat = {CLASS_PRIEST_ID, 2, true};
    healer.party = {QGR::Seat{CLASS_WARRIOR_ID, 1, false}};
    Check(Price(healer, JOIN_TUNING, KNOWING).bar < Price(Invited(0.75f, 0, 0), JOIN_TUNING, KNOWING).bar,
          "join: the fit lowers the bar (a healer for a person's group without one)");
}

// Exhaustive over a closed grid: a stranger's verdict is the join rule's with the person as a member that has no
// figures of its own (QuestGroupRules::Join): take, level_gap, gain
void JoinAgrees()
{
    std::array<QGR::Seat, 3> const seats = {QGR::Seat{}, QGR::Seat{CLASS_WARRIOR_ID, 1, false},
                                            QGR::Seat{CLASS_PRIEST_ID, 2, true}};
    uint32_t cases = 0;
    uint32_t differ = 0;
    uint32_t takes = 0;
    std::string first;
    for (int gap = -MOST_GAP; gap <= MOST_GAP; ++gap)
        for (int step = 0; step <= 20; ++step)
            for (float const ownWorth : {0.0f, 5.0f, 10.0f})
                for (float const ownMinutes : {30.0f, 60.0f})
                    for (float const sharedMinutes : {20.0f, 60.0f})
                        for (bool const sharedIdle : {false, true})
                            for (QGR::Seat const& seat : seats)
                                for (QGR::Seat const& personSeat : seats)
                                    for (uint32_t const score : {0u, KNOWING.knowScore - 1})
                                    {
                                        Invitation invitation;
                                        invitation.own = {ownWorth, ownMinutes, false};
                                        float const worth = sharedIdle ? 0.0f : 0.5f * static_cast<float>(step);
                                        invitation.shared = {worth, sharedMinutes, sharedIdle};
                                        invitation.level = static_cast<uint8_t>(PERSON_LEVEL + gap);
                                        invitation.personLevel = PERSON_LEVEL;
                                        invitation.seat = seat;
                                        invitation.party = {personSeat};
                                        invitation.score = score;
                                        QGR::Member newcomer;
                                        newcomer.shared = invitation.shared;
                                        newcomer.alone = invitation.own;
                                        newcomer.level = invitation.level;
                                        newcomer.seat = seat;
                                        QGR::Member person;
                                        person.shared.idle = true;
                                        person.level = PERSON_LEVEL;
                                        person.seat = personSeat;
                                        std::array<QGR::Member, 1> const members = {person};
                                        QGR::Answer const answer = QGR::Join(newcomer, false, members, JOIN_TUNING);
                                        Reply const expected = answer == QGR::Answer::Join  ? Reply::Take
                                                               : answer == QGR::Answer::Gap ? Reply::Level
                                                                                            : Reply::Stranger;
                                        Reply const got = ReplyOf(invitation);
                                        ++cases;
                                        takes += got == Reply::Take;
                                        if (got != expected && !differ++)
                                            first = "gap " + std::to_string(gap) + " step " + std::to_string(step) +
                                                    " own " + std::to_string(ownWorth) + ": " + ReplyWord(got) +
                                                    " against " + QGR::Word(answer);
                                    }
    std::cout << "info: join agrees: " << cases << " cases, " << takes << " takes, " << differ << " differ\n";
    Check(differ == 0 && takes > 0 && takes < cases,
          "join agrees with the quest groups' join rule for a stranger over " + std::to_string(cases) + " cases (" +
              std::to_string(takes) + " takes)" + (differ ? ", first differing: " + first : ""));
}

QGR::Member MateOf(float shareOfOwn, uint8_t level = PERSON_LEVEL)
{
    QGR::Member member;
    member.alone = {10.0f, 60.0f, false};
    member.shared = {10.0f * shareOfOwn, 60.0f, false};
    member.level = level;
    return member;
}

Asked AskedOf(std::vector<Mate> mates)
{
    Asked asked;
    asked.personLevel = PERSON_LEVEL;
    for (size_t i = 0; i < mates.size(); ++i)
        asked.roster.push_back(Member{static_cast<uint32_t>(10 + i), Who::RandomBot, i == 0});
    asked.mates = std::move(mates);
    return asked;
}

Reply Joins(Asked const& asked) { return PersonJoins(asked, JOIN_TUNING, KNOWING); }

void PersonJoinRules()
{
    Mate const keen{MateOf(1.0f), 0};
    Asked four = AskedOf({keen, keen, keen, keen});
    std::array<QGR::Member, 4> const fourMembers = {keen.member, keen.member, keen.member, keen.member};
    QGR::Member newcomer = MateOf(2.0f);
    Check(Joins(four) == Reply::Take && QGR::Join(newcomer, false, fourMembers, JOIN_TUNING) == QGR::Answer::Full,
          "person joins: four bots let a person in (the cap does not count the person), where a fifth bot is full");
    Asked withPerson = AskedOf({keen});
    withPerson.roster.push_back(Member{99, Who::Person, false});
    Check(Joins(withPerson) == Reply::Full, "person joins: a group that holds a person already is full for another");
    Asked seated = AskedOf({keen, keen});
    seated.standing = Standing::Seated;
    Check(Joins(seated) == Reply::Busy, "person joins: a group held by a dungeon or elite party is busy");
    Asked apart = AskedOf({keen, Mate{MateOf(1.0f, PERSON_LEVEL + 5), 0}});
    Check(
        Joins(apart) == Reply::Level && Joins(AskedOf({keen, Mate{MateOf(1.0f, PERSON_LEVEL - 4), 0}})) == Reply::Take,
        "person joins: a member beyond the level gap refuses `level`, one at the gap takes");
    Check(Joins(AskedOf({keen, Mate{MateOf(0.5f), 0}})) == Reply::Stranger &&
              Joins(AskedOf({keen, Mate{MateOf(0.5f), SCORES.back()}})) == Reply::Take &&
              Joins(AskedOf({keen, Mate{MateOf(0.0f), SCORES.back()}})) == Reply::Gain,
          "person joins: a member that loses by the person says `stranger`; knowing the person carries it; no work "
          "with the person at all is `gain`");
    QGR::Member idleMate = MateOf(0.0f);
    idleMate.shared.idle = true;
    Check(Joins(AskedOf({keen, Mate{idleMate, 0}})) == Reply::Stranger,
          "person joins: a member with no stop near the person has no pass (its time there earns nothing, GR16d)");

    // Groups-3 GC21 (GC.15): an unpriced mate is busy, a priced mate that refuses speaks first; full, seated and level
    // come before it; a group that makes no plan is asked by those three alone
    Mate const unpriced{MateOf(0.0f), 0, Weighed::NotYet};
    Mate const loses{MateOf(0.5f), 0};
    Check(Joins(AskedOf({keen, unpriced})) == Reply::Busy && Joins(AskedOf({unpriced, unpriced})) == Reply::Busy,
          "person joins: an unpriced mate gives `busy`");
    Check(Joins(AskedOf({unpriced, loses})) == Reply::Stranger && Joins(AskedOf({loses, unpriced})) == Reply::Stranger,
          "person joins: a priced mate that refuses speaks before an unpriced one");
    Mate const far{MateOf(0.0f, PERSON_LEVEL + 5), 0, Weighed::NotYet};
    Asked unpricedFull = AskedOf({unpriced});
    unpricedFull.roster.push_back(Member{99, Who::Person, false});
    Asked unpricedSeated = AskedOf({far});
    unpricedSeated.standing = Standing::Seated;
    Check(Joins(unpricedFull) == Reply::Full && Joins(unpricedSeated) == Reply::Busy &&
              Joins(AskedOf({keen, far})) == Reply::Level,
          "person joins: full, seated and level come before the price");
    Mate const meet{MateOf(0.0f), 0, Weighed::NoPlan};
    Check(Joins(AskedOf({meet, meet})) == Reply::Take &&
              Joins(AskedOf({meet, Mate{MateOf(0.0f, PERSON_LEVEL + 5), 0, Weighed::NoPlan}})) == Reply::Level,
          "person joins: a group that makes no plan answers by full, busy and level alone");

    // Exhaustive for strangers: the group takes exactly when every member passes the join rule's stay test at the size
    // with the person in (QuestGroupRules::Stays)
    std::array<float, 5> const shares = {0.0f, 0.5f, 0.8f, 0.9f, 1.0f};
    uint32_t cases = 0;
    uint32_t differ = 0;
    uint32_t takes = 0;
    std::vector<QGR::Member> variants;
    for (float const share : shares)
        for (uint32_t const friendScore : {0u, 200u})
            for (float const sociability : {0.0f, 1.0f})
            {
                QGR::Member member = MateOf(share);
                member.friendScore = friendScore;
                member.sociability = sociability;
                variants.push_back(member);
            }
    for (size_t count = 1; count <= 3; ++count)
    {
        size_t total = 1;
        for (size_t i = 0; i < count; ++i)
            total *= variants.size();
        for (size_t code = 0; code < total; ++code)
        {
            std::vector<Mate> mates;
            bool allStay = true;
            for (size_t i = 0, rest = code; i < count; ++i, rest /= variants.size())
            {
                QGR::Member const& member = variants[rest % variants.size()];
                mates.push_back(Mate{member, KNOWING.knowScore - 1});
                allStay = allStay && QGR::Stays(member, JOIN_TUNING, count + 1);
            }
            Reply const got = Joins(AskedOf(mates));
            ++cases;
            takes += got == Reply::Take;
            differ += (got == Reply::Take) != allStay || (got != Reply::Take && got != Reply::Stranger);
        }
    }
    std::cout << "info: person joins agrees: " << cases << " groups, " << takes << " take, " << differ << " differ\n";
    Check(differ == 0 && takes > 0 && takes < cases,
          "person joins agrees with the stay term of the join rule for strangers over " + std::to_string(cases) +
              " groups (" + std::to_string(takes) + " take)");
}

// The decision table for the user's reading (NOTES, Facts GR17): T take, L level, G gain, S stranger
void JoinTable()
{
    std::cout
        << "info: join table, a lone bot invited by a person alone (own plan 10 quests/60 min, share = overlap of "
           "it), KnowScore "
        << KNOWING.knowScore << ", CloseFriendScore " << JOIN_TUNING.CloseFriendScore << ", LevelGap "
        << JOIN_TUNING.LevelGap << "; columns: gap -6..+6 (bot minus person)\n";
    for (uint32_t const score : SCORES)
        for (float const overlap : OVERLAPS)
        {
            std::string row;
            for (int gap = -MOST_GAP; gap <= MOST_GAP; ++gap)
                row += std::string(row.empty() ? "" : " ") + Letter(ReplyOf(Invited(overlap, gap, score)));
            std::cout << "info: join score " << score << " overlap " << overlap << ": " << row << "\n";
        }
    for (Standing const standing : {Standing::Free, Standing::Paired})
    {
        std::cout << "info: join " << (standing == Standing::Free ? "lone" : "paired")
                  << " within the gap, rows overlap 0/0.25/0.5/0.75/1, columns score 0/30/60/100/200/400/600\n";
        for (float const overlap : OVERLAPS)
        {
            std::string row;
            for (uint32_t const score : SCORES)
            {
                Priced const priced = Price(Invited(overlap, 0, score, standing), JOIN_TUNING, KNOWING);
                char worth[16];
                std::snprintf(worth, sizeof(worth), "%.2f", priced.worth / Invited(0.0f, 0, 0).own.Rate());
                row += std::string(row.empty() ? "" : "  ") + Letter(priced.reply) + " " + worth;
            }
            std::cout << "info: join overlap " << overlap << ": " << row << "\n";
        }
    }
}
// Groups-2 GR20: group_aim's rule, the aim it sets, the stay rule's aim term and a person's invitation gates
void AimRules()
{
    AimAsk ask;
    Check(AimAsked(ask) == AimReply::NotCompany, "aim: no company refuses first");
    ask.company = true;
    Check(AimAsked(ask) == AimReply::NotOwner, "aim: a company the person does not own refuses");
    ask.owner = true;
    Check(AimAsked(ask) == AimReply::Set, "aim: questing (quest 0) is set");
    ask.quest = 52;
    Check(AimAsked(ask) == AimReply::NotGroup, "aim: a quest that asks no group refuses");
    ask.groupQuest = true;
    Check(AimAsked(ask) == AimReply::Set, "aim: an elite quest is set");
    Check(AimFor(0).kind == Kind::Questing && AimFor(0).target == 0, "aim: quest 0 is questing");
    Check(AimFor(52).kind == Kind::EliteQuest && AimFor(52).target == 52, "aim: a quest is an elite quest's aim");
    // Groups-3 GC10: a dungeon: the company's own checks first, then its room, then its bots' answer
    AimAsk named;
    named.dungeon = 4;
    named.reply = AimReply::Set;
    Check(AimAsked(named) == AimReply::NotCompany, "aim: a dungeon asks for a company, too");
    named.company = true;
    Check(AimAsked(named) == AimReply::NotOwner, "aim: a dungeon asks for the company's owner, too");
    named.owner = true;
    Check(AimAsked(named) == AimReply::Set, "aim: a dungeon a bot goes to is set");
    for (AimReply const reply : {AimReply::Level, AimReply::NoWay, AimReply::NotThere})
    {
        named.reply = reply;
        Check(AimAsked(named) == reply, "aim: with no willing bot the answer is its reason");
    }
    named.room = false;
    Check(AimAsked(named) == AimReply::NoRoom, "aim: a raid or a sixth member has no room in a dungeon");

    Check(StaysFor(true, 0, false) && !StaysFor(false, 0, false), "stay: without an aim the review decides");
    Check(StaysFor(false, 52, true), "stay: the aim's quest still open keeps the member");
    Check(!StaysFor(false, 52, false), "stay: the aim's quest done or dropped: the review decides");

    Check(HoldsQuestOrder(52, 52, true), "order: the company's open aim takes no member off the company's plan");
    Check(!HoldsQuestOrder(52, 52, false), "order: the aim's quest done, its hand-in is ordered as ever");
    Check(!HoldsQuestOrder(52, 60, true), "order: another quest is ordered as ever");
    Check(!HoldsQuestOrder(0, 52, true) && !HoldsQuestOrder(0, 0, true), "order: a company without an elite aim");

    Check(!PersonInviteOpen(0, false, false), "invite: GroupInvitationPermission 0 declines a person's invitation");
    Check(PersonInviteOpen(1, false, false) && PersonInviteOpen(2, false, false), "invite: permission 1 or 2 opens");
    Check(!PersonInviteOpen(2, true, false), "invite: a battleground queue declines");
    Check(PersonInviteOpen(2, true, true), "invite: a guild mate's invitation passes the queue");
    Check(!PersonInviteOpen(0, true, true), "invite: permission 0 declines a guild mate too");
    // F-U4: the answer to a person is said when it is a decline, or a take that joined (an expired or cancelled
    // invitation joins nothing: the bot does not tell the person it joined)
    Check(AnswerSaid(true, true) && !AnswerSaid(true, false), "answer: a take is said only once the bot joined");
    Check(AnswerSaid(false, false) && AnswerSaid(false, true), "answer: a decline is said as it is");

    Book book;
    Check(book.Set(MakeCompany(7, 9, {Kind::Questing, 0}), 100) == Book::Result::Ok, "aim: a company is set");
    Check(book.SetAim(7, Kind::EliteQuest, 1234) && book.ByAsker(7)->origin == Kind::EliteQuest &&
              book.ByAsker(7)->target == 1234 && book.ByAsker(7)->asker == 7 && book.ByAsker(7)->group == 9,
          "aim: SetAim changes the company's aim, not its owner or group");
    Check(
        book.SetAim(7, Kind::Questing, 0) && book.ByAsker(7)->origin == Kind::Questing && book.ByAsker(7)->target == 0,
        "aim: back to questing");
    Check(!book.SetAim(8, Kind::Questing, 0), "aim: an asker without a purpose refuses");
}
// GC7 (GR.25): which of the user's packets reach the bots of their own group, and whose a dungeon key is
void PersonButtonRules()
{
    Check(ReachesCompany(0x19D) && ReachesCompany(0x322) && ReachesCompany(0x3C6),
          "buttons: a shared quest, a ready check and its end reach the group's bots");
    uint32_t reached = 0;
    for (uint32_t opcode = 0; opcode <= 0xFFFF; ++opcode)
        reached += ReachesCompany(static_cast<uint16_t>(opcode));
    Check(reached == 3, "buttons: no other packet of the user reaches them");

    struct Row
    {
        char const* name;
        bool selfBot, otherPersonMaster, personInGroup, leaves;
    };
    Row const rows[] = {
        {"a bot group loots its keys", false, false, false, false},
        {"a company bot leaves the key to the person", false, false, true, true},
        {"an account alt leaves it to its master", false, true, true, true},
        {"an alt whose master is elsewhere leaves it too", false, true, false, true},
        {"a self bot loots keys for itself", true, false, true, false},
    };
    for (Row const& row : rows)
        Check(LeavesKeyToPerson(row.selfBot, row.otherPersonMaster, row.personInGroup) == row.leaves,
              std::string("key: ") + row.name);
}

// Groups-3 GC19: what a bot would only sell is left to a person that can use it
void RollRules()
{
    Check(LeavesRoll(false, false, true), "roll: only the person can use it, the bot passes");
    Check(!LeavesRoll(true, false, true) && !LeavesRoll(false, true, true) && !LeavesRoll(false, false, false),
          "roll: a need, an item of the bot's own use and one nobody uses stay the bot's vote");
}
}  // namespace

int main()
{
    KindRules();
    WhoRules();
    MasterRules();
    StandRules();
    CommandRules();
    LeadRules();
    StepTable();
    UnchangedRosters();
    Sequences();
    WiringTable();
    AfterRules();
    CompanySetRules();
    WishTable();
    WishSearch();
    WishBoard();
    JoinWords();
    JoinInvariants();
    JoinAgrees();
    PersonJoinRules();
    JoinTable();
    AimRules();
    PersonButtonRules();
    RollRules();
    std::cout << "company-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
