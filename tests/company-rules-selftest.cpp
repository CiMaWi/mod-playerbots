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
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "CompanyRules.h"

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
              ParseKind("company") == Kind::Company && ValidKind(4) && !ValidKind(5),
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
              !GroupPurposeRules::ReopensAs(Kind::Company, Kind::Dungeon) &&
              !GroupPurposeRules::ReopensAs(Kind::Questing, Kind::Company),
          "no purpose reopens as or from a company");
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

    Check(WaitsForRaise(Who::RandomBot, false, company),
          "raise: a random bot in a person's group waits for a resurrection without a master");
    Check(!WaitsForRaise(Who::RandomBot, false, bots) && !WaitsForRaise(Who::RandomBot, false, {random2, alt}),
          "raise: a random bot among bots releases at once, as before");
    Check(WaitsForRaise(Who::AccountBot, true, company) && !WaitsForRaise(Who::AccountBot, false, company) &&
              WaitsForRaise(Who::SelfBot, true, bots) && !WaitsForRaise(Who::SelfBot, false, company),
          "raise: an alt or a self bot keeps upstream's master test");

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
}  // namespace

int main()
{
    KindRules();
    WhoRules();
    MasterRules();
    CommandRules();
    LeadRules();
    StepTable();
    UnchangedRosters();
    Sequences();
    WiringTable();
    AfterRules();
    CompanySetRules();
    std::cout << "company-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
