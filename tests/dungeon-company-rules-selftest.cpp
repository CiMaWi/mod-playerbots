/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of a dungeon party with a person (src/Bot/DungeonCompanyRules.h, groups-3 GC8, plan section 3.3 to
// 3.8). Six invariants over generated orders of events, played on the real purpose book and CompanyRules::Step:
// 1. a group with a person and a bot holds a company or a dungeon purpose, never both, never none;
// 2. the asker of a dungeon purpose is a bot of the group, and a person leads while one is there;
// 3. no member goes in before a person stands inside, none after it said it stays out;
// 4. no run starts without a word, a ready check or the person's own step, and no two go first;
// 5. every wait ends by the person's act or a named bound, never by silence alone;
// 6. a party of bots alone answers as GroupPurposeRules does.
// Then the words of a run (GC13): each word at each moment has one answer, a refused one its reason, and a generated
// person's words against the wishes that ask for them; the party's owner (See) once a second on the real board. Then
// the plan's single answers by name.

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "BridgeTexts.h"
#include "CompanyWishes.h"
#include "DungeonCompanyRules.h"

namespace
{
using namespace DungeonCompanyRules;
using GroupPurposeRules::Book;
using GroupPurposeRules::MemberPlace;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else if (++failed <= 40)
        std::cout << "FAIL: " << what << "\n";
}

constexpr uint32_t GROUP = 77;
constexpr uint32_t DUNGEON_MAP = 36;
constexpr uint32_t LEAVE_SECONDS = 900;
constexpr uint32_t ENTRY_SECONDS = 1800;
constexpr uint32_t DEADLINE = 4000000000u;

class Dice
{
public:
    explicit Dice(uint32_t seed) : _engine(seed) {}
    uint32_t Below(uint32_t count) { return _engine() % count; }
    bool Coin() { return Below(2) == 0; }

private:
    std::mt19937 _engine;
};

// The game around the rules: it does what they answer, and keeps its own record of what the person said and did
struct World
{
    struct Body
    {
        Member member;
        bool inside = false;
    };

    Book book;
    std::vector<Body> bodies;
    Word word;
    bool started = false;
    bool ending = false;
    bool ahead = false;    // the person walked ahead since the last wipe
    bool allowed = false;  // the oracle: a word or a check since the last wipe or hold
    bool held = false;     // the oracle: the newest word is hold
    uint32_t wayLeader = 0;
    uint32_t next = 10;
    bool parted = false;  // an end released the bots of a person's party
    std::string trace;

    Party PartyNow() const
    {
        Party party;
        for (Body const& body : bodies)
            party.push_back(body.member);
        return party;
    }
    CompanyRules::Roster Roster() const
    {
        CompanyRules::Roster roster;
        for (Body const& body : bodies)
            roster.push_back({body.member.guid, body.member.who, body.member.leader});
        return roster;
    }
    bool Has(Who who) const
    {
        return std::any_of(bodies.begin(), bodies.end(), [who](Body const& body) { return body.member.who == who; });
    }
    bool PersonInside() const
    {
        return std::any_of(bodies.begin(), bodies.end(), [](Body const& body)
                           { return body.member.who == Who::Person && body.member.online && body.inside; });
    }
    Purpose const* Held() const { return book.ByGroup(GROUP); }

    void Lead(uint32_t guid)
    {
        for (Body& body : bodies)
            body.member.leader = body.member.guid == guid;
    }

    void AskCompany(CompanyRules::Event event)
    {
        CompanyRules::Outcome const outcome = CompanyRules::Step(Held(), event, Roster());
        switch (outcome.move)
        {
            case CompanyRules::Move::None:
                break;
            case CompanyRules::Move::Set:
                book.Set(CompanyRules::MakeCompany(outcome.owner, GROUP, outcome.aim), 1);
                break;
            case CompanyRules::Move::Replace:
                book.End(Held()->asker, outcome.reason);
                book.Set(CompanyRules::MakeCompany(outcome.owner, GROUP, outcome.aim), 1);
                break;
            case CompanyRules::Move::End:
                book.End(Held()->asker, outcome.reason);
                if (CompanyRules::Releases(outcome))
                    bodies.clear();
                break;
            case CompanyRules::Move::Reown:
                book.Reseat(Held()->asker, outcome.owner);
                break;
        }
        // A dungeon party's lead is Transition's
        bool const dungeon = Held() && Held()->kind == Kind::Dungeon;
        if (uint32_t const lead = CompanyRules::LeadTo(Roster()); lead && !dungeon)
            Lead(lead);
    }

    // GroupPurposeMgr::EndPurpose, as a normal end asks it (with the release)
    void EndDungeon(EndReason reason)
    {
        Kind const kind = Held()->kind;
        bool const withPerson = CompanyRules::IsCompany(Roster());
        started = ending = ahead = allowed = held = false;
        word = {};
        for (Body& body : bodies)
            body.inside = false;
        if (book.Return(Held()->asker))
        {
            if (CompanyRules::AsksAfterEnd(true, true, kind, reason))
                AskCompany(CompanyRules::Event::PurposeEnded);
            return;
        }
        book.End(Held()->asker, reason);
        if (CompanyRules::ReleasesAtEnd(true, kind, withPerson))
        {
            parted = parted || withPerson;
            bodies.clear();
        }
        if (CompanyRules::AsksAfterEnd(false, true, kind, reason, withPerson))
            AskCompany(CompanyRules::Event::PurposeEnded);
    }

    void Apply(Event event)
    {
        Outcome const outcome = Transition(Held(), event, PartyNow());
        if (outcome.leadTo)
            Lead(outcome.leadTo);
        switch (outcome.move)
        {
            case Move::None:
                break;
            case Move::Reopen:
            {
                Purpose request;
                request.asker = outcome.asker;
                request.kind = Kind::Dungeon;
                request.deadline = DEADLINE;
                book.Reopen(Held()->asker, request, 1);
                break;
            }
            case Move::Reseat:
                book.Reseat(Held()->asker, outcome.asker);
                break;
            case Move::End:
                EndDungeon(outcome.reason);
                break;
        }
        // Bots alone are the manager's as before: the leave of the bot that asked ends their dungeon
        if (Purpose const* held = Held();
            held && !Has(Who::Person) && held->kind == Kind::Dungeon && !CompanyRules::InRoster(Roster(), held->asker))
        {
            book.End(held->asker, EndReason::LostMember);
            bodies.clear();
        }
        AskCompany(event == Event::PersonLeft ? CompanyRules::Event::Leave : CompanyRules::Event::Join);
        // The core disbands a group of one
        if (bodies.size() < 2 && !bodies.empty())
        {
            if (Purpose const* held = Held())
                book.End(held->asker, GroupPurposeRules::DisbandReason(held->kind));
            bodies.clear();
        }
    }

    // Assembly and the manager bring the purpose to its next step
    void Advance()
    {
        Purpose const* held = Held();
        if (!held || held->kind != Kind::Dungeon)
            return;
        uint32_t const asker = held->asker;
        if (held->state == State::Assembling)
            book.Move(asker, State::Gathering);
        else if (held->state == State::Gathering)
        {
            book.Move(asker, State::Ready);
            book.HandOver(asker, DEADLINE, 1);
        }
        else if (held->step == 0)
            book.SetOut(asker);
        else if (held->step == GroupPurposeRules::SET_OUT_STEP && AllInNow())
            book.AllIn(asker);
    }

    bool AllInNow() const
    {
        std::vector<Place> places;
        for (Body const& body : bodies)
            places.push_back({MemberPlace{body.member.who != Who::Person && body.member.online, body.member.online,
                                          body.inside ? DUNGEON_MAP : 0u, body.inside ? 5u : 0u},
                              body.member.who == Who::Person, body.member.online, body.member.goes});
        return AllIn(Has(Who::Person), GROUP, DUNGEON_MAP, places);
    }

    Entry EntryOf(Body const& body) const
    {
        Purpose const& held = *Held();
        return {Has(Who::Person), held.kind,        held.state, held.step, DUNGEON_MAP, body.inside ? DUNGEON_MAP : 0u,
                PersonInside(),   body.member.goes, ending};
    }
};

void CheckWorld(World const& world, std::string const& at)
{
    bool const shares = world.Has(Who::Person) && world.Has(Who::RandomBot);
    Purpose const* held = world.Held();
    if (shares)
    {
        Check(held && (held->kind == Kind::Company || held->kind == Kind::Dungeon) && world.book.Size() == 1,
              "1: a person and a bot hold one company or dungeon" + at);
        auto const leader = std::find_if(world.bodies.begin(), world.bodies.end(),
                                         [](World::Body const& body) { return body.member.leader; });
        Check(leader != world.bodies.end() && leader->member.who == Who::Person, "2: a person leads" + at);
    }
    if (held && held->kind == Kind::Dungeon)
        Check(std::any_of(world.bodies.begin(), world.bodies.end(), [held](World::Body const& body)
                          { return body.member.guid == held->asker && body.member.who == Who::RandomBot; }),
              "2: the asker is a bot of the group" + at);
    Check(!world.parted, "1: a dungeon's end releases nobody beside a person" + at);
    Check(world.book.Holds(), "the book holds" + at);
}

// Who goes first is one member of the party, the same for every member that asks
void CheckWayLeader(World& world, Dice& dice, std::string const& at)
{
    if (!world.Has(Who::Person))
        return;
    Party party = world.PartyNow();
    uint32_t const first = WayLeader(party, world.word.lead, world.wayLeader);
    std::rotate(party.begin(), party.begin() + dice.Below(static_cast<uint32_t>(party.size())), party.end());
    auto const member =
        std::find_if(party.begin(), party.end(), [first](Member const& each) { return each.guid == first; });
    Check(member != party.end() && WayLeader(party, world.word.lead, world.wayLeader) == first,
          "4: one member goes first" + at);
    if (member != party.end())
        Check(member->who == Who::Person ||
                  (member->tank && member->alive && member->online && member->goes && world.word.lead != Lead::User),
              "4: only a living tank bot goes before the person, never after \"I'll lead\"" + at);
    world.wayLeader = first;
}

void Play(uint32_t seed, int& dungeons, int& starts, int& entries)
{
    Dice dice(seed);
    World world;
    auto const add = [&world, &dice](Who who, bool leader)
    {
        World::Body body;
        body.member.guid = world.next++;
        body.member.who = who;
        body.member.leader = leader;
        body.member.tank = dice.Below(3) == 0;
        body.member.goes = dice.Below(4) != 0;
        body.member.worth = static_cast<float>(dice.Below(3));
        world.bodies.push_back(body);
    };
    // Formed by a person, or a bots' questing party a person joins
    bool const byPerson = dice.Coin();
    add(byPerson ? Who::Person : Who::RandomBot, true);
    add(Who::RandomBot, false);
    if (!byPerson)
    {
        Purpose questing;
        questing.asker = world.bodies.front().member.guid;
        questing.group = GROUP;
        questing.kind = Kind::Questing;
        questing.state = State::Ready;
        world.book.Set(questing, 1);
        if (dice.Coin())
        {
            Purpose request;
            request.kind = Kind::Dungeon;
            request.deadline = DEADLINE;
            world.book.Reopen(questing.asker, request, 1);
        }
    }
    world.Apply(Event::Changed);

    for (int step = 0; step < 60 && !world.bodies.empty(); ++step)
    {
        uint32_t const roll = dice.Below(20);
        World::Body& body = world.bodies[dice.Below(static_cast<uint32_t>(world.bodies.size()))];
        bool const person = body.member.who == Who::Person;
        Purpose const* held = world.Held();
        bool const dungeon = held && held->kind == Kind::Dungeon;
        bool const withPerson = world.Has(Who::Person);
        auto const hear = [&world](Heard heard) { world.word = After(world.word, heard); };
        world.trace += " " + std::to_string(roll) + ":" + std::to_string(body.member.guid);
        std::string const at = " (seed " + std::to_string(seed) + ", events" + world.trace + ")";
        switch (roll)
        {
            case 0:
                if (world.bodies.size() < 5)
                {
                    add(dice.Below(3) == 0 ? Who::Person : Who::RandomBot, false);
                    world.Apply(Event::Changed);
                }
                break;
            case 1:
            {
                bool const led = body.member.leader;
                uint32_t const guid = body.member.guid;
                std::erase_if(world.bodies, [guid](World::Body const& each) { return each.member.guid == guid; });
                if (led && !world.bodies.empty())
                    world.bodies.front().member.leader = true;
                world.Apply(person ? Event::PersonLeft : Event::Changed);
                break;
            }
            case 2:
            case 3:
                world.Apply(Event::Asked);
                dungeons += !dungeon && world.Held() && world.Held()->kind == Kind::Dungeon;
                break;
            case 4:
                if (!person)
                {
                    body.member.goes = !body.member.goes;
                    world.Apply(Event::Changed);
                }
                break;
            case 5:
                body.member.alive = !body.member.alive;
                break;
            case 6:
                body.member.online = !body.member.online;
                break;
            case 7:
                hear(Heard::IllLead);
                break;
            case 8:
                hear(Heard::YouLead);
                break;
            case 9:
                hear(dice.Coin() ? Heard::Go : Heard::ReadyCheck);
                world.allowed = true;
                world.held = false;
                break;
            case 10:
                hear(Heard::Hold);
                world.allowed = false;
                world.held = true;
                break;
            case 11:
                hear(Heard::Wipe);
                world.started = world.ahead = world.allowed = world.held = false;
                break;
            case 12:
                if (dungeon && person)
                    body.inside = !body.inside;
                break;
            case 13:
                if (dungeon && world.PersonInside())
                    world.ahead = true;
                break;
            case 14:
                if (dungeon && dice.Below(4) == 0)
                    world.EndDungeon(dice.Coin() ? EndReason::Done : EndReason::Failed);
                break;
            case 15:
                if (dungeon && !person)
                    body.inside = false;
                break;
            default:
                world.Advance();
                break;
        }
        CheckWorld(world, at);
        CheckWayLeader(world, dice, at);

        held = world.Held();
        if (!held || held->kind != Kind::Dungeon)
            continue;
        for (World::Body& each : world.bodies)
        {
            if (each.member.who == Who::Person || !each.member.online || !GoesInWithPerson(world.EntryOf(each)))
                continue;
            if (world.Has(Who::Person))
                Check(world.PersonInside() && each.member.goes, "3: a member goes in after a person, if it goes" + at);
            if (dice.Coin())
            {
                each.inside = true;
                ++entries;
            }
        }
        if (!world.Has(Who::Person) || !withPerson || world.started)
            continue;
        StartFacts facts;
        facts.withPerson = true;
        facts.allIn = world.AllInNow();
        facts.run = world.word.run;
        facts.userInside = world.PersonInside();
        facts.userYards = world.ahead ? 21.0f : 5.0f;
        if (MayStart(facts) != Start::No)
        {
            Check(world.PersonInside() && (world.allowed || (world.ahead && !world.held)),
                  "4: a run starts by a word, a check or the person's own step" + at);
            world.started = true;
            ++starts;
        }
    }
}

Scene AnyScene(Dice& dice)
{
    Scene scene;
    scene.withPerson = true;
    scene.started = dice.Coin();
    scene.userLeads = dice.Below(3) == 0;
    scene.run = static_cast<Run>(dice.Below(3));
    scene.botsIn = dice.Below(3) != 0;
    scene.userOnline = dice.Below(6) != 0;
    scene.userAlive = dice.Below(6) != 0;
    scene.userInside = dice.Below(6) != 0;
    scene.userFights = dice.Below(6) == 0;
    scene.userNear = dice.Below(3) != 0;
    scene.userLow = dice.Coin();
    scene.userEats = dice.Coin();
    scene.besideSeconds = scene.userNear ? dice.Below(40) : 0;
    scene.waited = dice.Below(3000);
    scene.said = dice.Coin();
    scene.leaveSeconds = LEAVE_SECONDS;
    scene.entrySeconds = ENTRY_SECONDS;
    return scene;
}

// The person's act that ends a wait of its own
void Act(Scene& scene, Wait what)
{
    switch (what)
    {
        case Wait::Dead:
            scene.userAlive = true;
            break;
        case Wait::Outside:
            scene.userInside = true;
            break;
        case Wait::StartWord:
            scene.run = Run::Go;
            scene.started = true;
            break;
        case Wait::Held:
            scene.run = Run::Go;
            break;
        case Wait::Away:
            scene.userNear = true;
            break;
        case Wait::Rest:
            scene.userLow = false;
            break;
        case Wait::None:
        case Wait::LoggedOut:
        case Wait::Members:
            break;
    }
}

void Waits(uint32_t seed)
{
    Dice dice(seed);
    std::set<Wait> seen;
    for (int i = 0; i < 20000; ++i)
    {
        Scene scene = AnyScene(dice);
        Waiting const now = WaitsFor(scene);
        seen.insert(now.what);
        std::string const at = " (wait " + std::to_string(static_cast<int>(now.what)) + ", scene " + std::to_string(i) +
                               " of seed " + std::to_string(seed) + ")";
        Check(!now.say || (now.what != Wait::None && !scene.said &&
                           (now.what == Wait::StartWord || scene.waited >= SAY_SECONDS)),
              "5: a wait is said once, after its grace" + at);
        if (now.what == Wait::None)
            continue;

        if (now.endsAfter)
        {
            bool const rest = now.what == Wait::Rest;
            uint32_t const bound = rest ? READY_SECONDS : now.what == Wait::LoggedOut ? LEAVE_SECONDS : ENTRY_SECONDS;
            uint32_t& clock = rest ? scene.besideSeconds : scene.waited;
            clock = bound - 1;
            bool const before = WaitsFor(scene).what == now.what;
            clock = bound;
            Check(now.endsAfter == bound && before && WaitsFor(scene).what != now.what,
                  "5: a bounded wait ends at its named bound" + at);
            Check(rest || now.what == Wait::LoggedOut || now.what == Wait::Members, "5: only these are bounded" + at);
            continue;
        }
        Scene silent = scene;
        for (uint32_t const seconds : {21u, 301u, 901u, 1801u, 100000u})
        {
            silent.waited = scene.waited + seconds;
            Check(WaitsFor(silent).what == now.what, "5: silence alone ends no wait for the person" + at);
        }
        Act(scene, now.what);
        Check(WaitsFor(scene).what != now.what, "5: the person's act ends the wait" + at);
    }
    Check(seen.size() == 9, "5: every wait was met");
}

// Invariant 6: the same facts to the rule of today
void BotsAlone(uint32_t seed)
{
    Dice dice(seed);
    for (int i = 0; i < 20000; ++i)
    {
        std::string const at = " (case " + std::to_string(i) + " of seed " + std::to_string(seed) + ")";
        Kind const kind = static_cast<Kind>(dice.Below(6));
        State const state = static_cast<State>(dice.Below(4));
        uint8_t const step = static_cast<uint8_t>(dice.Below(4));
        uint32_t const map = dice.Below(4) ? DUNGEON_MAP : 0;
        uint32_t const botMap = dice.Coin() ? DUNGEON_MAP : 1;
        Entry const entry{false, kind, state, step, map, botMap, dice.Coin(), dice.Coin(), dice.Coin()};
        Check(GoesInWithPerson(entry) == GroupPurposeRules::GoesIn(kind, state, step, map, botMap),
              "6: bots alone go in as before" + at);
        Check(MeetsWithPerson(entry) == GroupPurposeRules::StillMeeting(kind, state, step),
              "6: bots alone meet as before" + at);

        std::vector<Place> places;
        std::vector<MemberPlace> today;
        for (uint32_t count = dice.Below(6); count > 0; --count)
        {
            MemberPlace const place{dice.Below(9) != 0, dice.Below(9) != 0, dice.Below(9) ? DUNGEON_MAP : 1u,
                                    dice.Below(9) ? 5u : 6u, dice.Below(9) != 0};
            places.push_back({place, false, dice.Coin(), dice.Coin(), dice.Coin()});
            today.push_back(place);
        }
        uint32_t const group = dice.Below(5) ? GROUP : 0;
        Check(AllIn(false, group, map, places) == GroupPurposeRules::AllInside(group, map, today),
              "6: bots alone are all in as before" + at);
        Check(AllIn(false, group, map, places, true) == GroupPurposeRules::AllInside(group, map, today, true),
              "6: bots alone are all in by place as before" + at);

        uint32_t const setOut = 1000 + dice.Below(100);
        uint32_t const now = 1000 + dice.Below(4000);
        Check(EntryBoundEnds(false, step, setOut, dice.Below(5000), now, ENTRY_SECONDS) ==
                  GroupPurposeRules::EntryBoundPassed(step, setOut, now, ENTRY_SECONDS),
              "6: bots alone have the entry bound as before" + at);

        // The start: the book's own move, which only an all-in party makes
        Purpose purpose;
        purpose.asker = 3;
        purpose.group = GROUP;
        purpose.kind = Kind::Dungeon;
        purpose.state = State::Ready;
        purpose.step = step;
        purpose.deadline = DEADLINE;
        Book book;
        book.Admit(purpose);
        StartFacts start;
        start.allIn = step == GroupPurposeRules::ALL_IN_STEP;
        start.run = static_cast<Run>(dice.Below(3));
        start.userInside = dice.Coin();
        start.userFights = dice.Coin();
        Check((MayStart(start) != Start::No) == book.RunStarted(3, DEADLINE), "6: bots alone start as before" + at);

        EndFacts end;
        bool const ended = dice.Coin();
        end.driverEnd = ended ? GroupPurposeRules::RunEndReason(dice.Coin()) : EndReason::None;
        end.botInside = dice.Coin();
        end.leavingSince = 1000 + dice.Below(1000);
        end.now = end.leavingSince + dice.Below(2000);
        end.leaveSeconds = LEAVE_SECONDS;
        end.userOnline = dice.Coin();
        end.awaySeconds = dice.Below(2000);
        end.lastBossDown = dice.Coin();
        end.userLeads = dice.Coin();
        end.leaveWord = dice.Coin();
        end.wipesHere = dice.Below(4);
        bool const ends =
            ended && GroupPurposeRules::EndsHeldRun(end.botInside, end.leavingSince, end.now, LEAVE_SECONDS);
        Ending const ending = AtEnd(end);
        Check(ending.what == (ends ? Finish::End : Finish::None) && (!ends || ending.reason == end.driverEnd),
              "6: bots alone end as before" + at);

        Scene scene = AnyScene(dice);
        scene.withPerson = false;
        Waiting const waiting = WaitsFor(scene);
        Check(waiting.what == Wait::None && !waiting.say && !waiting.help, "6: bots alone wait for no person" + at);

        Party party;
        for (uint32_t guid = 3; guid < 3 + dice.Below(5); ++guid)
            party.push_back({guid, Who::RandomBot, guid == 3, dice.Coin(), dice.Coin(), dice.Coin(), dice.Coin()});
        purpose.kind = kind;
        Outcome const outcome = Transition(&purpose, dice.Coin() ? Event::Changed : Event::Asked, party);
        Check(outcome.move == Move::None && !outcome.leadTo &&
                  WayLeader(party, static_cast<Lead>(dice.Below(3)), dice.Below(6)) == 0,
              "6: bots alone keep their purpose, their leader and the driver's election" + at);

        EndReason const reason = static_cast<EndReason>(dice.Below(11));
        bool const release = dice.Coin();
        Check(CompanyRules::ReleasesAtEnd(release, kind, false) == release &&
                  CompanyRules::AsksAfterEnd(false, release, kind, reason, false) ==
                      (!release && kind != Kind::Company && reason != EndReason::Replaced) &&
                  CompanyRules::StandsWithPerson(false, kind, false) == (kind == Kind::Company),
              "6: bots alone are released, asked and taken as before" + at);
    }
}

void Changes()
{
    Member const user{1, Who::Person, true};
    Member const tank{3, Who::RandomBot, false, true, true, true, true, 1.0f};
    Member const mage{4, Who::RandomBot, false, true, true, false, true, 2.0f};
    Member const priest{5, Who::RandomBot, false, true, true, false, true, 2.0f};
    Purpose const company = CompanyRules::MakeCompany(1, GROUP, {Kind::EliteQuest, 1234});
    Book book;
    book.Admit(company);
    Outcome const asked = Transition(&company, Event::Asked, {user, tank, priest, mage});
    Check(asked.move == Move::Reopen && asked.asker == 4, "the asker has the greatest worth, ties by guid");
    Purpose request;
    request.kind = Kind::Dungeon;
    request.deadline = DEADLINE;
    Check(!book.Reopen(1, request, 1) && book.ByAsker(1)->kind == Kind::Company, "a company's request names its bot");
    request.asker = 4;
    Check(book.Reopen(1, request, 1) && !book.ByAsker(1) && book.ByGroup(GROUP)->asker == 4 &&
              book.ByGroup(GROUP)->origin == Kind::Company && book.Holds(),
          "the company reopens as a dungeon under the bot");
    Purpose const dungeon = *book.ByGroup(GROUP);
    Book restarted;
    Check(restarted.Admit(dungeon) == Book::Result::Ok, "a company's dungeon may be stored");
    Check(GroupPurposeRules::ReturnsAs(dungeon) == Kind::Dungeon && !book.Return(4),
          "it ends as itself: no company is left to a bot");
    Book walked;
    Check(walked.Set(company, 1) == Book::Result::Ok && walked.WalkIn(1, request, 1), "the person walked in");
    Purpose const* party = walked.ByGroup(GROUP);
    Check(party && party->asker == 4 && party->state == State::Ready &&
              party->step == GroupPurposeRules::SET_OUT_STEP && party->deadline == request.deadline &&
              party->origin == Kind::Company && walked.Holds(),
          "its party is Ready and set out at once, under its bot");
    Check(!walked.WalkIn(4, request, 1), "a dungeon party does not walk in again");
    Check(CompanyRules::StandsWithPerson(false, Kind::Dungeon, true) &&
              !CompanyRules::StandsWithPerson(false, std::nullopt, true),
          "its members stand with the person");

    Member stays = mage;
    stays.goes = false;
    Member stays2 = tank;
    stays2.goes = false;
    Check(Transition(&company, Event::Asked, {user, stays, stays2}).move == Move::None,
          "with no willing member the group stays a company");
    Outcome const seat = Transition(&dungeon, Event::Changed, {user, tank, priest});
    Check(seat.move == Move::Reseat && seat.asker == 5, "an asker that left passes the purpose on");
    Outcome const none = Transition(&dungeon, Event::Changed, {user, Member{2, Who::Person}});
    Check(none.move == Move::End && none.reason == EndReason::LostMember, "persons alone hold no dungeon party");
    Check(Transition(&dungeon, Event::PersonLeft, {mage, tank}).move == Move::None &&
              Transition(&dungeon, Event::PersonLeft, {mage, priest}).reason == EndReason::LostMember,
          "bots left behind go on with a tank, else end");
    Check(Transition(&dungeon, Event::PersonLeft, {Member{2, Who::Person}, mage, priest}).move == Move::None,
          "a second person keeps the party");
    Member botLeads = mage;
    botLeads.leader = true;
    Member joined = user;
    joined.leader = false;
    Check(Transition(&dungeon, Event::Changed, {botLeads, joined}).leadTo == 1, "a person that joins gets the lead");
}

void Judged()
{
    DungeonWish::Tuning const tuning;
    DungeonWish::Dungeon const open{DUNGEON_MAP, 17, 24, true, true, 10.0f, false, 45.0f, 0.5f};
    auto const judge = [&tuning](DungeonWish::Dungeon const& dungeon, uint8_t level = 20, bool locked = false)
    { return Judge(&dungeon, level, locked, tuning); };
    Check(judge(open) == Answer::Goes && judge(open, 17) == Answer::Goes && judge(open, 24) == Answer::Goes,
          "a member in the band goes");
    Check(judge(open, 16) == Answer::Level && judge(open, 25) == Answer::Level, "outside the band: level");
    DungeonWish::Dungeon closed = open;
    closed.tierOpen = false;
    DungeonWish::Dungeon unknown = open;
    unknown.offered = false;
    Check(judge(closed) == Answer::NotThere && judge(unknown) == Answer::NotThere &&
              Judge(nullptr, 20, false, tuning) == Answer::NotThere && judge(open, 20, true) == Answer::NotThere,
          "closed, unknown, not in the catalogue or locked out: not_there");
    DungeonWish::Dungeon noWalk = open;
    noWalk.walkMinutes = -1.0f;
    DungeonWish::Dungeon finder = noWalk;
    finder.finder = true;
    Check(judge(noWalk) == Answer::NoWay && judge(finder) == Answer::NoWay, "no way on foot, the finder's is none");
    Check(ANSWER_WORDS[1] == "level" && ANSWER_WORDS[2] == "no_way" && ANSWER_WORDS[3] == "not_there", "the words");
}

void Inside()
{
    MemberPlace const in{true, true, DUNGEON_MAP, 5};
    MemberPlace const out{true, true, 0, 0};
    MemberPlace const userIn{false, true, DUNGEON_MAP, 5};
    Place const user{userIn, true};
    Check(AllIn(true, GROUP, DUNGEON_MAP, {user, {in}}), "the person and its bot are all in");
    Check(!AllIn(true, GROUP, DUNGEON_MAP, {user, {in}, {out}}) &&
              AllIn(true, GROUP, DUNGEON_MAP, {user, {in}, {out, false, true, false}}) &&
              AllIn(true, GROUP, DUNGEON_MAP, {user, {in}, {out, false, false}}),
          "a bot that goes is waited for, one that stays out or is offline is not");
    Check(!AllIn(true, GROUP, DUNGEON_MAP, {{userIn, true, false}, {in}}) &&
              !AllIn(true, GROUP, DUNGEON_MAP, {{{false, true, 0, 0}, true}, {in}}) &&
              !AllIn(true, GROUP, DUNGEON_MAP, {user}),
          "without the person, or without a bot, nobody is all in");
    Check(AllIn(true, GROUP, DUNGEON_MAP, {user, {in}, {out, false, true, true, true}}) &&
              AllIn(true, GROUP, DUNGEON_MAP, {user, {out, false, true, true, true}}) &&
              !AllIn(true, GROUP, DUNGEON_MAP, {user, {in}, {out, false, true, true, false}}) &&
              !AllIn(true, GROUP, DUNGEON_MAP, {{{false, true, 0, 0}, true}, {in, false, true, true, true}}),
          "waits: all are in without the bot that waits outside, and it is counted again once freed");

    Entry entry{true, Kind::Dungeon, State::Ready, GroupPurposeRules::RUN_STEP, DUNGEON_MAP, 0, true, true, false};
    Check(GoesInWithPerson(entry), "a late bot goes in while the run goes");
    Check(WayInOf(entry, false) == GroupPurposeRules::WayIn::Walk &&
              WayInOf(entry, true) == GroupPurposeRules::WayIn::Finder,
          "on foot, or by the finder where the catalogue says so");
    entry.byFinder = true;
    Check(WayInOf(entry, false) == GroupPurposeRules::WayIn::Finder,
          "where the finder took the group, by its teleport");
    entry.personInside = false;
    Check(WayInOf(entry, false) == GroupPurposeRules::WayIn::None, "not before the person, by the finder either");
    entry.personInside = true;
    entry.byFinder = false;
    entry.ending = true;
    Check(!GoesInWithPerson(entry), "not once the run ended");

    // PvE development WPE34: a raid's leader goes in first
    Entry raid{false, Kind::Raid, State::Ready, GroupPurposeRules::SET_OUT_STEP, DUNGEON_MAP, 0};
    Check(WayInOf(raid, false) == GroupPurposeRules::WayIn::Walk, "a raid's leader walks in");
    raid.leads = false;
    Check(WayInOf(raid, false) == GroupPurposeRules::WayIn::Behind, "its members wait behind the leader");
    raid.leaderIn = true;
    Check(WayInOf(raid, false) == GroupPurposeRules::WayIn::Walk, "and walk once it is inside");

    uint8_t const step = GroupPurposeRules::SET_OUT_STEP;
    Check(!EntryBoundEnds(true, step, 1000, 0, 90000, ENTRY_SECONDS) &&
              !EntryBoundEnds(true, step, 1000, 5000, 5000 + ENTRY_SECONDS - 1, ENTRY_SECONDS) &&
              EntryBoundEnds(true, step, 1000, 5000, 5000 + ENTRY_SECONDS, ENTRY_SECONDS),
          "the entry bound counts from the person's entry");
    Check(!EntryBoundEnds(true, GroupPurposeRules::ALL_IN_STEP, 1000, 5000, 90000, ENTRY_SECONDS),
          "all in, the person's word has no bound");

    // Dungeons-4 WJ1b: the wait for the word is not the entry's; a bot that dies and rises outside after it is waited
    // for with the whole bound
    MemberPlace const body{true, true, DUNGEON_MAP, 5, false};
    Check(!AllIn(true, GROUP, DUNGEON_MAP, {user, {body}}) && AllIn(true, GROUP, DUNGEON_MAP, {user, {body}}, true),
          "a bot's body is inside by place only");
    uint32_t clock = 1000;
    EntryLook look{true, GroupPurposeRules::ALL_IN_STEP, true, true, true, false, 5000, 90000, ENTRY_SECONDS};
    Check(EntryMoveOf(look, clock) == EntryMove::None && clock == 90000, "the word is waited for");
    look.allIn = look.allPlaced = false;
    look.ending = true;
    Check(EntryMoveOf(look, clock) == EntryMove::None, "a party that leaves is not sent in again");
    look.ending = false;
    Check(EntryMoveOf(look, clock) == EntryMove::StepOut, "a bot outside again: it goes in again");
    look.step = step;
    look.now += ENTRY_SECONDS - 1;
    Check(EntryMoveOf(look, clock) == EntryMove::None, "with the whole bound");
    ++look.now;
    Check(EntryMoveOf(look, clock) == EntryMove::Bound, "and no longer");
}

void FirstAndStart()
{
    Member user{1, Who::Person, true};
    Member const tank{3, Who::RandomBot, false, true, true, true};
    Member const tank2{4, Who::RandomBot, false, true, true, true};
    Member const mage{5, Who::RandomBot};
    Check(WayLeader({user, tank, mage}, Lead::Unsaid, 0) == 3 && WayLeader({user, tank}, Lead::User, 3) == 1 &&
              WayLeader({user, tank}, Lead::Bot, 1) == 3 && WayLeader({user, mage}, Lead::Bot, 0) == 1,
          "a tank bot goes first, the person by its word or without a tank bot");
    Check(WayLeader({user, tank, tank2}, Lead::Unsaid, 4) == 4, "the tank bot that goes first keeps it");
    Member dead = tank2;
    dead.alive = false;
    Check(WayLeader({user, tank, dead}, Lead::Unsaid, 4) == 3 && WayLeader({user, dead}, Lead::Unsaid, 4) == 1,
          "a dead one passes it on, to the person without another");
    user.tank = true;
    Check(WayLeader({user, tank}, Lead::Unsaid, 0) == 1 && WayLeader({user, tank}, Lead::Bot, 0) == 3,
          "a person that tanks goes first until it says otherwise");

    StartFacts facts{true, true, Run::Unsaid, true, 20.0f, false};
    Check(MayStart(facts) == Start::No, "the person at the entry starts nothing");
    facts.userYards = 20.5f;
    Check(MayStart(facts) == Start::Ahead, "the person walking ahead starts the run");
    facts.run = Run::Hold;
    Check(MayStart(facts) == Start::No, "not while it said to hold");
    facts.run = After({}, Heard::ReadyCheck).run;
    Check(MayStart(facts) == Start::Word, "an answered ready check is a word");
    facts.allIn = false;
    Check(MayStart(facts) == Start::No, "nothing starts before all are in");
    Word const kept = After(After({}, Heard::IllLead), Heard::Wipe);
    Check(kept.lead == Lead::User && After({Lead::Unsaid, Run::Go}, Heard::Wipe).run == Run::Unsaid,
          "a wipe asks for a new word and keeps who goes first");
}

using CompanyRules::WishKind;
using CompanyRules::WishNow;
using CompanyRules::WishState;

// Every kept word, every word heard and every moment
void EveryWord()
{
    int taken = 0;
    int refused = 0;
    int wrong = 0;
    for (uint8_t packed = 0; packed < WORD_COUNT; ++packed)
        for (uint8_t said = 0; said <= static_cast<uint8_t>(Heard::Back); ++said)
            for (uint32_t bits = 0; bits < 32; ++bits)
                for (WishKind const open :
                     {WishKind::None, WishKind::StartRun, WishKind::LeaveDungeon, WishKind::Errand})
                {
                    Word const word = Unpacked(packed);
                    Heard const heard = static_cast<Heard>(said);
                    Moment const moment{(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0, open,
                                        (bits & 16) != 0};
                    Hearing const hearing = Hear(word, heard, moment);
                    Word const& now = hearing.word;
                    bool ok = Packed(Unpacked(Packed(now))) == Packed(now) && Packed(word) == packed;
                    bool const leads = heard == Heard::IllLead || heard == Heard::YouLead;
                    bool const answers = heard == Heard::Go || heard == Heard::Hold || heard == Heard::ReadyCheck;
                    if (hearing.why == Refused::None)
                        ++taken;
                    else
                    {
                        ++refused;
                        ok = ok && Packed(now) == packed && (leads || answers);
                        ok = ok && (hearing.why == Refused::NoWish) == answers;
                        ok = ok && (hearing.why != Refused::NoDungeon || !moment.dungeon) &&
                             (hearing.why != Refused::NoTank || (moment.dungeon && !moment.tankBot));
                    }
                    // Outside a dungeon party the person's words go elsewhere
                    if (!moment.dungeon && (leads || answers))
                        ok = ok && hearing.why != Refused::None;
                    // Who goes first changes by its own two words only, the way out by an answer to its question only
                    ok = ok && (leads || now.lead == word.lead);
                    if (answers && open != WishKind::LeaveDungeon)
                        ok = ok && now.leave == word.leave;
                    ok = ok && (heard != Heard::ReadyCheck || now.leave != Leave::Go || word.leave == Leave::Go);
                    // Nobody outside starts or holds the run
                    if (answers && !moment.userInside)
                        ok = ok && now.run == word.run;
                    // "Wait" on a run that goes is the pause, "go ahead" its end
                    if (heard == Heard::Hold && moment.dungeon && moment.userInside && moment.started &&
                        open != WishKind::LeaveDungeon && word.leave != Leave::Go)
                        ok = ok && now.run == Run::Hold && Hear(now, Heard::Go, moment).word.run == Run::Go;
                    // Behind the person there is nothing to start: only a pause or the leave question takes "go ahead"
                    bool const goes = heard == Heard::Go || heard == Heard::ReadyCheck;
                    if (goes && moment.userLeads && open != WishKind::LeaveDungeon && word.run != Run::Hold)
                        ok = ok && hearing.why != Refused::None;
                    if (heard == Heard::ReadyCheck && moment.userLeads && open == WishKind::LeaveDungeon &&
                        moment.dungeon && moment.userInside && !moment.started && word.leave != Leave::Go)
                        ok = ok && hearing.why == Refused::None;
                    // "I'll lead" takes back a start not begun, and no pause
                    if (heard == Heard::IllLead && moment.dungeon)
                        ok = ok && now.run == (!moment.started && word.run == Run::Go ? Run::Unsaid : word.run);
                    wrong += ok ? 0 : 1;
                }
    std::cout << "words: " << taken << " taken, " << refused << " refused\n";
    Check(!wrong && taken && refused, "each word at each moment has one answer: " + std::to_string(wrong) + " wrong");
    Check(Packed(Unpacked(WORD_COUNT)) == 0 && Packed(Unpacked(255)) == 0, "a number no word has says nothing");
}

// A generated person against the party's questions: the speaker's wish is fed by RunWish and stepped by
// CompanyRules::Step, a word is heard by Hear and handed on to the wish as Go or Hold. The run starts by MayStart
void Questions(uint32_t seed, int& starts, int& leaves, int& says)
{
    Dice dice(seed);
    CompanyRules::Clocks const clocks{5, 10};
    CompanyRules::Wish wish;
    Word word;
    bool started = false;
    bool inside = true;
    bool dead = false;
    uint32_t wipes = 0;
    uint32_t exits = 0;
    uint32_t away = 0;
    bool left = false;
    std::set<std::pair<WishKind, uint32_t>> said;
    std::string const at = " (seed " + std::to_string(seed) + ")";
    for (uint32_t second = 1; second < 4000; second += 1 + dice.Below(60))
    {
        auto const open = [&wish] { return CompanyRules::Detail::Open(wish.state) ? wish.kind : WishKind::None; };
        auto const asked = [&]
        {
            EndFacts end;
            end.withPerson = true;
            end.userInside = inside;
            end.userAlive = !dead;
            end.awaySeconds = inside ? 0 : second - away;
            end.wipesHere = wipes;
            end.leaveWord = word.leave == Leave::Go;
            end.saidWait = word.leave == Leave::Stay;
            end.botInside = true;
            end.now = second;
            end.leavingSince = end.leaveWord ? second : 0;
            end.leaveSeconds = LEAVE_SECONDS;
            // Groups-4 GD1: a silent person's bound ends the party, and with it these questions
            left = AtEnd(end).what == Finish::WalkOut && !end.leaveWord;
            Check(!left || (!inside && !dead && word.leave == Leave::Unsaid && end.awaySeconds >= LEAVE_SECONDS),
                  "7: the bots leave by a clock only a person silent outside" + at);
            return RunWish({!dead && inside, started, inside, word, AtEnd(end).what, wipes, exits, open()});
        };
        uint32_t const event = dice.Below(12);
        CompanyRules::Word handed = CompanyRules::Word::None;
        if (event == 0 && inside && started)
        {
            started = false;
            dead = true;
            ++wipes;
            word = After(word, Heard::Wipe);
        }
        else if (event == 1 && dead)
            dead = false;
        else if (event == 2 && inside && !dead)
        {
            inside = false;
            away = second;
            ++exits;
        }
        else if (event == 3 && !inside)
        {
            inside = true;
            word = After(word, Heard::Back);
        }
        else if (event < 7 && event > 3)
        {
            Heard const heard = event == 4 ? Heard::Go : event == 5 ? Heard::Hold : Heard::ReadyCheck;
            Moment const moment{true, inside, started, true, open()};
            Hearing const hearing = Hear(word, heard, moment);
            if (moment.open != WishKind::None && inside && !started && word.leave != Leave::Go)
                Check(hearing.why == Refused::None, "7: an open question takes every answer" + at);
            word = hearing.word;
            if (hearing.why == Refused::None && moment.open != WishKind::None)
                handed = heard == Heard::Hold || (heard == Heard::ReadyCheck && moment.open == WishKind::LeaveDungeon)
                             ? CompanyRules::Word::Hold
                             : CompanyRules::Word::Go;
        }

        WishNow const now = asked();
        if (left)
            return;
        CompanyRules::Stepped const step = CompanyRules::Step(wish, {second * 1000, handed, now, false}, clocks);
        wish = step.wish;
        if (step.say)
        {
            ++says;
            Check(said.insert({wish.kind, wish.target}).second, "7: a question is said once per occasion" + at);
            Check(wish.kind != WishKind::StartRun || (word.run == Run::Unsaid && !started),
                  "7: a start already answered is not asked" + at);
        }
        if (wish.kind == WishKind::LeaveDungeon && wish.state == WishState::Going)
        {
            Check(word.leave == Leave::Go, "7: the wish to leave is done by the person's word only" + at);
            ++leaves;
            return;
        }
        if (now.kind != WishKind::None)
            Check(CompanyRules::Detail::Same(wish, now) && CompanyRules::Detail::Open(wish.state),
                  "7: what is asked stays open until its answer" + at);
        StartFacts facts{true, inside && !dead, word.run, inside, 0.0f, false};
        if (!started && MayStart(facts) != Start::No)
        {
            Check(word.run == Run::Go, "7: the run starts by the person's word" + at);
            started = true;
            ++starts;
        }
    }
}

void Lines()
{
    Member const user{1, Who::Person, true};
    Member const tank{3, Who::RandomBot, false, true, true, true};
    Member const mage{5, Who::RandomBot};
    Check(SpeakerOf({user, tank, mage}, 3, 5) == 3 && SpeakerOf({user, tank, mage}, 1, 5) == 5,
          "the bot that goes first speaks, behind a person the asker does");
    Member dead = tank;
    dead.alive = false;
    Check(HasTankBot({user, dead}) && !HasTankBot({user, mage}), "a dead tank bot is still the party's tank");

    Waiting waiting;
    waiting.say = true;
    int lines = 0;
    for (uint8_t wait = 0; wait <= static_cast<uint8_t>(Wait::Rest); ++wait)
    {
        waiting.what = static_cast<Wait>(wait);
        lines += LineOf(waiting, Finish::None, false) == WAIT_FOR_YOU ? 1 : 0;
        std::string const word = WaitWord(waiting.what);
        bool worded = waiting.what == Wait::None;
        for (BridgeTexts::Lookups::WaitText const& text : BridgeTexts::Lookups::GROUP_WAITS)
            worded = worded || word == text.Word;
        Check(worded && word.empty() == (waiting.what == Wait::None), "a wait has its word and its text: " + word);
    }
    Check(lines == 4, "a wait for the person is said: dead, outside, away, at rest");
    waiting.say = false;
    Check(LineOf(waiting, Finish::None, false).empty() && LineOf(waiting, Finish::Follow, false) == RUN_DONE &&
              LineOf(waiting, Finish::Follow, true).empty(),
          "a wait is said when it is due, the run's end once");

    namespace S = BridgeTexts::Starters;
    int sentences = 0;
    for (WishKind const kind : {WishKind::StartRun, WishKind::LeaveDungeon})
        sentences +=
            S::SentenceOf(CompanyRules::WishKindWord(kind)) && S::SentenceOf(CompanyRules::WishKindWord(kind))->Asks;
    for (std::string_view const line : {WAIT_FOR_YOU, RUN_DONE, NEEDS_YOU})
        sentences += S::SentenceOf(line) && !S::SentenceOf(line)->Asks;
    Check(sentences == 5 && !S::SentenceOf("next_place"),
          "each question and each line of a dungeon party has its sentence");

    StartFacts start{true, true, Run::Go, true, 0.0f, false};
    Facts facts = FactsOf(3, start, {}, {});
    Check(facts.first == 3 && facts.withPerson && facts.mayStart && !facts.held && !facts.ends, "facts: it may start");
    start.run = Run::Hold;
    facts = FactsOf(3, start, {Wait::Held}, {});
    Check(!facts.mayStart && facts.held && facts.waits == Wait::Held, "facts: held");
    start.run = Run::Go;
    facts = FactsOf(3, start, {}, {Finish::WalkOut, EndReason::Cancelled});
    Check(!facts.mayStart && facts.ends, "facts: a party on its way out starts nothing");
    facts = FactsOf(3, {false, true}, {}, {});
    Check(!facts.first && !facts.withPerson && facts.mayStart && !facts.held, "facts: bots alone elect by themselves");
}

// A ready check: the person's word once every member that goes said ready
void ReadyChecks()
{
    Party const party = {{1, Who::Person, true}, {2, Who::Person}, {3, Who::RandomBot}, {4, Who::RandomBot}};
    Party outside = party;
    outside[3].goes = false;
    ReadyCheck check;
    Check(!AllReady(check, party, 3, true), "ready: no check is open");
    check = {1, {}};
    Check(!AllReady(check, party, 3, true) && !AllReady(check, party, 3, true) && !AllReady(check, party, 4, true) &&
              AllReady(check, party, 2, true) && !check.by,
          "ready: all but the one that asked, each once, and it is over");
    Check(!AllReady(check, party, 2, true), "ready: a late answer to a finished check says nothing");
    check = {1, {}};
    Check(!AllReady(check, party, 3, true) && !AllReady(check, party, 4, false) && !check.by &&
              !AllReady(check, party, 2, true),
          "ready: one that is not ready ends it");
    check = {1, {}};
    Check(
        !AllReady(check, outside, 4, false) && !AllReady(check, outside, 3, true) && AllReady(check, outside, 2, true),
        "ready: a bot that stays outside is not asked");
    Check(AnswerTo(WishKind::StartRun, Heard::ReadyCheck, {}) == CompanyRules::Word::Go &&
              AnswerTo(WishKind::LeaveDungeon, Heard::ReadyCheck, {}) == CompanyRules::Word::Hold &&
              AnswerTo(WishKind::LeaveDungeon, Heard::Go, {}) == CompanyRules::Word::Go &&
              AnswerTo(WishKind::Errand, Heard::Go, {}) == CompanyRules::Word::None &&
              AnswerTo(WishKind::StartRun, Heard::IllLead, {}) == CompanyRules::Word::None,
          "ready: a word answers the open question of the party only");
}

// The party's owner as the game runs it (GroupPurposeMgr::SeeParty): See once a second, its question on the board
struct Owned
{
    Party party = {{1, Who::Person, true}, {3, Who::RandomBot, false, true, true, true}, {5, Who::RandomBot}};
    Watch watch;
    Look look;
    Facts facts;
    Ending ending;
    CompanyWishes::Board board;
    std::vector<std::pair<uint32_t, std::string>> says;  // the speaker, what it said

    Owned()
    {
        look.now = 1000;
        look.ready = true;
        look.step = GroupPurposeRules::SET_OUT_STEP;
        look.asker = 5;
        look.leaveSeconds = 900;
        look.entrySeconds = 30;
        look.askLeaveSeconds = 60;
    }

    void Pass(uint32_t seconds = 1)
    {
        for (uint32_t i = 0; i < seconds; ++i)
        {
            ++look.now;
            Once();
        }
    }

    WishKind Open() const
    {
        auto const told = board.TellOf(watch.speaker);
        return told && CompanyRules::Detail::Open(told->wish.state) ? told->wish.kind : WishKind::None;
    }

    void Once()
    {
        look.open = Open();
        Seen const seen = See(watch, party, look);
        look.word = seen.word;
        if (seen.forget)
            board.Forget(seen.forget);
        if (seen.asks.kind != WishKind::None || board.Open(watch.speaker))
        {
            board.NotePlan(watch.speaker, 9, seen.asks, {}, false);
            CompanyWishes::Ticked const step = board.Tick(watch.speaker, 9, look.now * 1000, false, {5, 10});
            if (step.say)
                says.emplace_back(watch.speaker, CompanyRules::WishKindWord(step.wish.kind));
        }
        if (!seen.line.empty())
            says.emplace_back(watch.speaker, seen.line);
        facts = seen.facts;
        ending = seen.ending;
        // GroupPurposeMgr::NoteRunEnd
        if (facts.done)
            look.driverEnd = EndReason::Done;
    }

    // GroupPurposeMgr::HearPerson
    Refused Say(Heard heard)
    {
        Moment const moment{true,
                            look.userInside,
                            Goes(watch, look.ready, look.step),
                            HasTankBot(party),
                            Open(),
                            UserLeadsRun(party, look.word.lead)};
        Hearing const hearing = Hear(look.word, heard, moment);
        if (hearing.why != Refused::None)
            return hearing.why;
        look.word = hearing.word;
        if (CompanyRules::Word const answer = AnswerTo(moment.open, heard, hearing.word);
            answer != CompanyRules::Word::None)
            board.Answer(watch.speaker, answer);
        Once();
        return Refused::None;
    }

    void AllIn()
    {
        Pass();
        look.userInside = true;
        Pass();
        look.botsIn = look.botInside = true;
        look.step = GroupPurposeRules::ALL_IN_STEP;
        Pass();
    }
};

void Owner()
{
    {
        Owned run;
        run.Pass(100);
        Check(run.says.empty() && !run.facts.mayStart && run.facts.waits == Wait::Outside && run.facts.first == 3,
              "owner: before the person came in nothing is said");
        run.AllIn();
        Check(run.says.size() == 1 && run.says[0] == std::pair<uint32_t, std::string>{3, "start_run"} &&
                  !run.facts.mayStart && run.facts.waits == Wait::StartWord,
              "owner: all in, the tank bot asks");
        run.Pass(600);
        Check(run.says.size() == 1 && !run.facts.mayStart, "owner: it asks once and waits however long");
        Check(run.Say(Heard::Hold) == Refused::None && run.facts.held && !run.facts.mayStart, "owner: held at once");
        run.Pass(600);
        Check(run.says.size() == 1 && run.facts.held, "owner: a hold has no end and is not asked again");
        Check(run.Say(Heard::Go) == Refused::None && run.facts.mayStart && !run.facts.held, "owner: go starts");
        run.look.step = GroupPurposeRules::RUN_STEP;
        run.Pass(2);
        Check(run.Open() == WishKind::None && run.facts.waits == Wait::None, "owner: the start answers the question");
        Check(run.Say(Heard::Go) == Refused::NoWish, "owner: go on a run that goes answers nothing");
        Check(run.Say(Heard::Hold) == Refused::None && run.facts.held && run.Open() == WishKind::None,
              "owner: a pause has no wish on the board");
        Check(run.Say(Heard::Go) == Refused::None && !run.facts.held && run.facts.mayStart, "owner: it goes on");
        Check(run.says.size() == 1, "owner: a word needs no line");
    }
    {
        Owned run;
        run.AllIn();
        run.look.userYards = AHEAD_YARDS + 1.0f;
        run.Pass();
        Check(run.facts.mayStart && run.look.word.run == Run::Unsaid, "owner: the person walks ahead");
        Check(run.Say(Heard::Hold) == Refused::None && !run.facts.mayStart, "owner: wait outranks its step");
    }
    {
        Owned run;
        run.AllIn();
        Check(run.Say(Heard::IllLead) == Refused::None && run.facts.first == 1 && run.watch.speaker == 3,
              "owner: the person goes first");
        run.Pass(10);
        Check(run.Open() == WishKind::None && run.facts.waits == Wait::None && run.says.size() == 1,
              "owner: behind it nobody waits for a word to start, the open question ends");
        run.Say(Heard::Go);
        run.look.step = GroupPurposeRules::RUN_STEP;
        run.Pass(3);
        Check(run.watch.speaker == 5 && !run.board.TellOf(3), "owner: then the asker speaks behind the person");
        Check(run.Say(Heard::YouLead) == Refused::None && run.facts.first == 3 && run.watch.speaker == 3,
              "owner: and the tank bot when it goes first again");
        run.party[1].alive = false;
        run.Pass();
        Check(run.facts.first == 1, "owner: while its only tank bot is dead the person goes first");
        run.party[1].alive = true;
        run.Pass();
        Check(run.facts.first == 3, "owner: and the tank bot again once it is raised");
        run.party.erase(run.party.begin() + 1);
        run.Pass();
        Check(run.facts.first == 1 && run.watch.speaker == 5, "owner: without its tank bot the person goes first");
        Check(run.Say(Heard::YouLead) == Refused::NoTank, "owner: and no bot can");
    }
    {
        Owned run;
        run.AllIn();
        run.Say(Heard::IllLead);
        Check(run.Say(Heard::Go) == Refused::NoWish && run.Say(Heard::ReadyCheck) == Refused::NoWish &&
                  run.look.word.run == Run::Unsaid,
              "owner: behind the person there is nothing to start");
        Check(run.Say(Heard::YouLead) == Refused::None, "owner: then the bot goes first");
        run.Pass(5);
        Check(run.Open() == WishKind::StartRun && !run.facts.mayStart, "owner: and asks anew");
    }
    {
        Owned run;
        run.AllIn();
        run.Say(Heard::Go);
        Check(run.Say(Heard::IllLead) == Refused::None && run.look.word.run == Run::Unsaid && !run.facts.mayStart,
              "owner: who goes first takes back a start not begun");
    }
    {
        Owned run;
        run.AllIn();
        run.Say(Heard::Go);
        run.look.step = GroupPurposeRules::RUN_STEP;
        run.Pass(2);
        Check(run.Say(Heard::IllLead) == Refused::None && run.look.word.run == Run::Go &&
                  run.Say(Heard::Hold) == Refused::None && run.Say(Heard::Go) == Refused::None &&
                  run.look.word.run == Run::Go && !run.facts.held,
              "owner: a pause of a person who goes first ends by go");
    }
    {
        Owned run;
        run.AllIn();
        run.Say(Heard::IllLead);
        run.look.userInside = false;
        run.Pass(62);
        Check(run.Open() == WishKind::LeaveDungeon && run.Say(Heard::Go) == Refused::None && run.facts.ends,
              "owner: asked whether to leave, the person who goes first is answered");
    }
    {
        Owned run;
        run.AllIn();
        Check(run.Open() == WishKind::StartRun && run.Say(Heard::YouLead) == Refused::None,
              "owner: asked whether to begin, the person has the party go first");
        Check(run.look.word.run == Run::Go && run.facts.mayStart && run.facts.first == 3,
              "owner: and that is its word");
        run.look.step = GroupPurposeRules::RUN_STEP;
        run.Pass(2);
        Check(run.Open() == WishKind::None && run.says.size() == 1, "owner: it answers the question, nothing is asked");
    }
    {
        Owned run;
        run.AllIn();
        run.Say(Heard::Hold);
        Check(run.Say(Heard::YouLead) == Refused::None && run.facts.held && !run.facts.mayStart,
              "owner: after a wait, who goes first is no word to start");
        run.Pass(5);
        Check(run.Open() == WishKind::StartRun && run.facts.held, "owner: the question stays held");
        Check(run.Say(Heard::Go) == Refused::None && run.facts.mayStart, "owner: go starts it");
    }
    {
        Owned run;
        run.party.erase(run.party.begin() + 1);
        run.AllIn();
        run.Pass(600);
        Check(run.facts.first == 1 && run.says.empty() && run.facts.waits == Wait::None,
              "owner: without a tank bot nobody asks for a start");
        Check(run.Say(Heard::Hold) == Refused::None && run.facts.held && run.facts.waits == Wait::Held,
              "owner: the person's wait holds the party behind it too");
    }
    {
        Owned run;
        run.AllIn();
        run.Say(Heard::Go);
        run.look.step = GroupPurposeRules::RUN_STEP;
        run.Pass(2);
        run.says.clear();
        run.party[0].alive = false;
        run.look.userInside = false;
        run.Pass(SAY_SECONDS + 100);
        Check(run.says.size() == 1 && run.says[0].second == WAIT_FOR_YOU && run.facts.waits == Wait::Dead,
              "owner: a dead person is waited for, said once, and is not away");
        run.party[0].alive = true;
        run.Pass(59);
        Check(run.Open() == WishKind::None, "owner: a person just out is not asked");
        run.Pass(3);
        Check(run.Open() == WishKind::LeaveDungeon && run.watch.exits == 1, "owner: out for long, the party asks");
        Check(run.Say(Heard::Hold) == Refused::None && run.look.word.leave == Leave::Stay && !run.facts.ends,
              "owner: stay");
        run.look.userInside = true;
        run.Pass(2);
        Check(run.look.word.leave == Leave::Unsaid && run.Open() == WishKind::None, "owner: back in, all is forgotten");
        run.look.userInside = false;
        run.says.clear();
        run.Pass(62);
        Check(std::count(run.says.begin(), run.says.end(), std::pair<uint32_t, std::string>{3, "leave_dungeon"}) == 1,
              "owner: out again it asks anew");
        Check(run.Say(Heard::Go) == Refused::None && run.facts.ends && !run.facts.mayStart, "owner: they leave");
        run.Pass(5);
        Check(run.facts.ends && run.Say(Heard::Hold) == Refused::NoWish, "owner: a party on its way out goes");
    }
    {
        Owned run;
        run.Pass();
        run.look.userInside = true;
        run.Pass(10);
        Check(run.facts.waits == Wait::Members && run.says.empty(), "owner: the bots are on their way in");
        run.Pass(60);
        Check(run.facts.waits == Wait::StartWord, "owner: past the bound nobody waits for the missing");
        run.look.driverEnd = EndReason::Done;
        run.Pass(5);
        Check(std::count(run.says.begin(), run.says.end(), std::pair<uint32_t, std::string>{3, "run_done"}) == 1,
              "owner: the run's end is said once");
    }
}

// GC18: from the last boss to the company
void WayOut()
{
    auto const told = [](Owned const& run, uint32_t who, char const* what)
    { return std::count(run.says.begin(), run.says.end(), std::pair<uint32_t, std::string>{who, what}); };
    auto const started = [](Owned& run)
    {
        run.AllIn();
        run.Say(Heard::Go);
        run.look.step = GroupPurposeRules::RUN_STEP;
        run.Pass(2);
        run.says.clear();
    };
    {
        Owned run;
        started(run);
        run.look.lastBossDown = true;
        run.Pass(3);
        Check(!run.facts.done && run.facts.first == 3, "way out: the bots' run ends by its driver, not by a boss");
        run.party[1].alive = false;
        run.Pass(3);
        Check(run.facts.first == 1 && !run.facts.done, "way out: nor because its tank bot died at the last boss");
        run.party[1].alive = true;
        run.look.driverEnd = EndReason::Done;
        run.Pass();
        Check(run.facts.done && !run.facts.ends && told(run, 3, "run_done") == 1,
              "way out: the one that went first says that it is done");
        run.Pass(2 * run.look.leaveSeconds);
        Check(run.facts.first == 1 && !run.facts.ends && run.ending.what == Finish::Follow && run.says.size() == 1 &&
                  run.facts.waits == Wait::None && run.Open() == WishKind::None,
              "way out: then the party follows the person for as long as it stays, past every bound");
        Check(run.Say(Heard::Hold) == Refused::None && run.facts.held && run.Say(Heard::Go) == Refused::None &&
                  !run.facts.held,
              "way out: it still waits at a word");
        run.party[0].alive = run.look.userInside = false;
        run.Pass(600);
        Check(!run.facts.ends, "way out: a ghost on its way back is waited for");
        run.party[0].alive = true;
        run.says.clear();
        run.Pass();
        Check(run.facts.ends && run.facts.done && run.ending.what == Finish::WalkOut, "way out: it left, the bots go");
        run.Pass(60);
        Check(run.says.empty() && run.facts.waits == Wait::None && run.Open() == WishKind::None,
              "way out: a party that leaves says no wait and asks nothing");
        run.look.userInside = true;
        run.Pass(5);
        Check(run.facts.ends, "way out: it is not undone");
        run.look.botInside = false;
        run.Pass();
        Check(run.ending.what == Finish::End && run.ending.reason == EndReason::Done, "way out: all out, done");
    }
    {
        Owned run;
        started(run);
        run.Say(Heard::IllLead);
        run.look.lastBossDown = true;
        run.Pass();
        Check(run.facts.done && told(run, 5, "run_done") == 1, "way out: the last boss ends a run the person led");
        run.look.driverEnd = EndReason::Failed;
        run.Pass(5);
        Check(run.facts.done, "way out: also one whose driver had failed");
    }
    {
        Owned run;
        started(run);
        run.look.userInside = false;
        run.Pass(62);
        Check(run.Open() == WishKind::LeaveDungeon, "way out: a person gone in mid-run is asked");
        run.Say(Heard::Go);
        Check(run.facts.ends && !run.facts.done && run.ending.reason == EndReason::Cancelled,
              "way out: its word gives the run up");
        run.Pass(run.look.leaveSeconds - 1);
        Check(run.ending.what == Finish::WalkOut, "way out: the bound counts from the leaving");
        run.Pass(2);
        Check(run.ending.what == Finish::End, "way out: and ends it with a bot inside");
    }
    for (bool const leads : {false, true})
    {
        // Groups-4 GD1: the person walked out of the run, whoever goes first
        auto const out = [&started, leads](Owned& run)
        {
            started(run);
            if (leads)
                run.Say(Heard::IllLead);
            run.look.userInside = false;
            run.Pass();
        };
        // The bots' walk out and the purpose's end after it
        auto const left = [](Owned& run)
        {
            if (!run.facts.ends || run.facts.done || run.ending.what != Finish::WalkOut)
                return false;
            run.look.botInside = false;
            run.Pass();
            return run.ending.what == Finish::End && run.ending.reason == EndReason::Cancelled;
        };
        {
            Owned run;
            out(run);
            run.Pass(run.look.leaveSeconds - 1);
            Check(!run.facts.ends && run.Open() == WishKind::LeaveDungeon &&
                      told(run, 3, "leave_dungeon") + told(run, 5, "leave_dungeon") == 1,
                  "silent: a second before the bound the party still asks and stands");
            run.Pass();
            Check(left(run), "silent: at the bound it leaves");
        }
        {
            Owned run;
            out(run);
            run.Pass(100);
            Check(run.Say(Heard::Hold) == Refused::None && run.look.word.leave == Leave::Stay, "silent: it says wait");
            run.Pass(3600);
            Check(!run.facts.ends, "silent: then it is waited for past every bound");

            Owned gone;
            out(gone);
            gone.Pass(100);
            gone.Say(Heard::Hold);
            gone.party[0].online = false;
            gone.Pass(gone.look.leaveSeconds);
            Check(!gone.facts.ends, "silent: a logout after a wait has its own bound");
            gone.Pass();
            Check(left(gone), "silent: and that one no word lifts");

            run.look.userInside = true;
            run.Pass(5);
            run.says.clear();
            run.look.userInside = false;
            run.Pass(run.look.leaveSeconds);
            Check(!run.facts.ends && run.Open() == WishKind::LeaveDungeon && !run.says.empty(),
                  "silent: out again after a wait it is asked anew");
            run.Pass();
            Check(left(run), "silent: with a new bound");
        }
        {
            Owned run;
            out(run);
            run.Pass(14 * 60);
            run.look.userInside = true;
            run.Pass(30 * 60);
            Check(!run.facts.ends && run.Open() == WishKind::None, "silent: back inside in time it is no more asked");
            run.look.userInside = false;
            run.Pass(run.look.leaveSeconds);
            Check(!run.facts.ends, "silent: the next way out counts from its own start");
        }
        {
            Owned run;
            out(run);
            run.Pass(100);
            run.Say(Heard::Hold);
            run.party[0].alive = false;
            run.Pass(3600);
            Check(!run.facts.ends && run.Open() == WishKind::None, "silent: out and dead is on its way back");
            run.look.userInside = true;
            run.Pass();
            run.party[0].alive = true;
            run.Pass(5);
            run.look.userInside = false;
            run.Pass(100);
            Check(run.Open() == WishKind::LeaveDungeon, "silent: back in as a ghost, the wait is spent as well");
            run.Pass(run.look.leaveSeconds);
            Check(left(run), "silent: and the bound is a new one");
        }
    }
    for (bool const leads : {false, true})
    {
        // GC19: a logout inside, whoever goes first
        Owned run;
        started(run);
        if (leads)
            run.Say(Heard::IllLead);
        run.party[0].online = run.look.userInside = false;
        run.Pass(run.look.leaveSeconds);
        Check(!run.facts.ends && run.facts.waits == Wait::LoggedOut && run.says.empty() && DeadlineWaits(run.watch),
              "logout: the party waits its bound");
        run.Pass(2);
        Check(run.facts.ends && run.ending.what == Finish::WalkOut, "logout: then the bots walk out");
        run.look.botInside = false;
        run.Pass();
        Check(run.ending.what == Finish::End && run.ending.reason == EndReason::Cancelled, "logout: and it ends");

        Owned back;
        started(back);
        back.party[0].online = back.look.userInside = false;
        back.Pass(back.look.leaveSeconds - 5);
        back.party[0].online = back.look.userInside = true;
        back.Pass(20);
        Check(!back.facts.ends && back.facts.waits == Wait::None, "logout: back in time, the run goes on");
    }
    {
        // GC19: after a server stop the watch is new and the step is the set-out's
        Owned run;
        started(run);
        run.Say(Heard::YouLead);
        run.look.word = After(run.look.word, Heard::Stop);
        run.watch = {};
        run.look.step = GroupPurposeRules::SET_OUT_STEP;
        run.party[0].online = run.look.userInside = false;
        run.Pass(2 * run.look.leaveSeconds);
        Check(!run.facts.ends && !run.facts.mayStart && run.facts.first == 3 && !DeadlineWaits(run.watch),
              "stop: the bots wait for the person, up to the purpose's deadline");
        run.party[0].online = true;
        run.AllIn();
        run.Pass(2);
        Check(!run.facts.mayStart && run.Open() == WishKind::StartRun, "stop: the person back in, it is asked anew");
        run.Say(Heard::Go);
        Check(run.facts.mayStart, "stop: and starts at its word");
    }
    Check(GoesOnWithout(true, 1, 1) && !GoesOnWithout(true, 0, 2) && !GoesOnWithout(true, 2, 0) &&
              !GoesOnWithout(false, 1, 1),
          "late: a person's party with a bot inside goes on without the late ones");
}

// GC17: a wipe with the person, from the last death to the next try
struct Fallen : Owned
{
    Fallen()
    {
        look.recoverSeconds = 300;
        AllIn();
        Say(Heard::Go);
        look.step = GroupPurposeRules::RUN_STEP;
        Pass(2);
        says.clear();
    }

    void All(bool alive)
    {
        for (Member& member : party)
            member.alive = alive;
    }

    // Everyone lies dead; the person's body too
    void Wipe(uint32_t place = 0)
    {
        look.place = place;
        All(false);
        look.livesInside = look.botsIn = false;
        look.userYards = 200.0f;
        Pass(3);
    }

    void BotsBack()
    {
        party[1].alive = party[2].alive = true;
        look.livesInside = look.botsIn = true;
        Pass(2);
    }

    void UserOut()
    {
        look.userInside = false;
        look.userYards = 0.0f;
        Pass(2);
    }

    void UserBack()
    {
        party[0].alive = true;
        look.userInside = look.livesInside = true;
        look.userYards = 0.0f;
        Pass(2);
    }

    int Said(std::string const& what) const
    {
        return static_cast<int>(
            std::count_if(says.begin(), says.end(), [&what](auto const& one) { return one.second == what; }));
    }
};

void AfterWipe()
{
    {
        Fallen run;
        run.Wipe();
        Check(run.facts.wipes == 1 && !run.facts.again && !run.facts.mayStart && run.look.word.run == Run::Unsaid &&
                  run.says.empty(),
              "wipe: the word before it is spent, and while all lie dead nothing is asked");
        run.UserOut();
        run.BotsBack();
        Check(run.facts.wipes == 1 && !run.facts.again && run.Said("start_run") == 1,
              "wipe: the bots are back and ask to try again");
        Check(run.Say(Heard::Go) == Refused::NoWish && !run.facts.again, "wipe: a ghost outside starts nothing");
        run.UserBack();
        run.Pass(600);
        Check(!run.facts.again && run.Said("start_run") == 1 && run.facts.waits == Wait::StartWord,
              "wipe: the person is back, they wait however long, asked once");
        Check(run.Say(Heard::Go) == Refused::None && run.facts.again && !run.facts.ends, "wipe: go, the next try");
        run.Pass(3);
        Check(run.Open() == WishKind::None && run.facts.waits == Wait::None && run.Say(Heard::Go) == Refused::NoWish,
              "wipe: the run goes, nothing is open");
    }
    {
        // wipe-gone
        Fallen run;
        run.Wipe();
        run.UserOut();
        run.BotsBack();
        run.Pass(4 * 3600);
        Check(!run.facts.again && !run.facts.ends && run.facts.waits == Wait::Dead && run.Open() == WishKind::StartRun,
              "wipe: a person that stays a ghost ends nothing and starts nothing");
    }
    {
        // The person first, and at once with its word
        Fallen run;
        run.Wipe();
        run.UserBack();
        Check(run.Say(Heard::Go) == Refused::None && !run.facts.again, "wipe: the word before the bots are back waits");
        run.Pass(50);
        run.BotsBack();
        Check(run.facts.again && run.facts.wipes == 1 && run.Said("start_run") == 0, "wipe: then none asks");
    }
    {
        // Its own step instead of the word, but only from the way in
        Fallen run;
        run.Wipe();
        run.BotsBack();
        Check(!run.facts.again, "wipe: the person's body far inside is no step ahead");
        run.party[0].alive = true;
        run.Pass(5);
        Check(!run.facts.again, "wipe: nor is a person that rose where it fell");
        run.look.userYards = 5.0f;
        run.Pass(2);
        Check(!run.facts.again, "wipe: beside the way in it waits like the others");
        run.look.userYards = AHEAD_YARDS + 5.0f;
        run.Pass();
        Check(run.facts.again && run.look.word.run == Run::Unsaid, "wipe: from there it walks ahead");
        run.look.userYards = 5.0f;
        run.Pass(5);
        Check(run.facts.again, "wipe: and need not stay ahead until the driver looks");
    }
    {
        // The second at one place
        Fallen run;
        for (int wipe = 1; wipe <= 2; ++wipe)
        {
            run.says.clear();
            run.Wipe(3);
            run.UserBack();
            Check(run.Said("leave_dungeon") == 0, "wipe: nothing is asked before the bots are back");
            run.BotsBack();
            Check(run.Said("leave_dungeon") == wipe - 1 && run.Said("start_run") == 2 - wipe && !run.facts.ends,
                  "wipe: the first asks to try again, the second whether to leave");
            if (wipe == 1)
                run.Say(Heard::Go);
            run.Pass(3);
        }
        Check(run.Say(Heard::Hold) == Refused::None && run.look.word.leave == Leave::Stay && !run.facts.again,
              "wipe: the person stays");
        run.Pass(3);
        Check(run.Said("start_run") == 1 && run.Say(Heard::Go) == Refused::None && run.facts.again,
              "wipe: then it is asked for the next try");
        run.Pass(3);
        run.says.clear();
        run.Wipe(4);
        run.UserBack();
        run.BotsBack();
        Check(run.Said("start_run") == 1 && run.Said("leave_dungeon") == 0, "wipe: a boss down since is a new place");
        run.Say(Heard::Go);
        run.Pass(3);
        run.Wipe(4);
        run.UserBack();
        run.BotsBack();
        Check(run.Open() == WishKind::LeaveDungeon && run.Say(Heard::Go) == Refused::None && run.facts.ends &&
                  !run.facts.again,
              "wipe: and a yes to leaving takes them out");
        run.look.userYards = AHEAD_YARDS + 5.0f;
        run.Pass(2);
        Check(run.facts.ends && !run.facts.again, "wipe: a step ahead does not turn them round");
    }
    {
        // The answer of a ghost holds over its way back (groups-4 GD1); a new way out ends it
        Fallen run;
        run.Wipe(3);
        run.UserBack();
        run.BotsBack();
        run.Say(Heard::Go);
        run.Pass(3);
        run.says.clear();
        run.Wipe(3);
        run.UserOut();
        run.BotsBack();
        Check(run.Said("leave_dungeon") == 1 && run.Say(Heard::Hold) == Refused::None, "wipe: a ghost says wait");
        run.UserBack();
        Check(run.look.word.leave == Leave::Stay && run.Open() == WishKind::StartRun && run.Said("start_run") == 1,
              "wipe: back inside it is asked for the next try, not again whether to leave");
        run.UserOut();
        run.party[0].alive = false;
        run.Pass(2);
        run.UserBack();
        Check(run.look.word.leave == Leave::Unsaid, "wipe: a walk out that ended in a death spends the wait");
    }
    {
        // A bot never comes back
        Fallen run;
        run.Wipe();
        run.UserBack();
        run.party[1].alive = true;
        run.Pass(280);
        Check(run.Open() == WishKind::None && !run.facts.again, "wipe: the missing bot is waited for");
        run.Pass(30);
        Check(run.Open() == WishKind::LeaveDungeon && !run.facts.ends, "wipe: past the bound they would go");
        run.Say(Heard::Hold);
        run.Pass(2);
        Check(run.Open() == WishKind::StartRun && run.Say(Heard::Go) == Refused::None && run.facts.again,
              "wipe: the person goes on without it");
    }
    {
        // Behind the person
        Fallen run;
        run.Say(Heard::IllLead);
        run.Wipe();
        run.UserBack();
        run.BotsBack();
        Check(run.facts.first == 1 && run.Said("start_run") == 0 && !run.facts.again, "wipe: behind it none asks");
        run.look.userYards = AHEAD_YARDS + 5.0f;
        run.Pass(2);
        run.look.userYards = 5.0f;
        run.Say(Heard::YouLead);
        run.Pass(2);
        Check(run.facts.again && run.facts.first == 3 && run.Said("start_run") == 0,
              "wipe: it went on itself, so the tank bot may lead without another word");
    }
    {
        // No wipe: somebody lived, or all walked out
        Fallen run;
        run.party[1].alive = run.party[2].alive = false;
        run.look.botsIn = false;
        run.Pass(30);
        run.party[0].alive = false;
        run.party[1].alive = run.look.livesInside = true;
        run.Pass(30);
        run.All(true);
        run.look.botsIn = true;
        run.Pass(3);
        Check(run.facts.wipes == 0 && run.facts.again && run.look.word.run == Run::Go,
              "wipe: a party of which one always lived did not wipe");
        run.look.livesInside = run.look.botsIn = run.look.userInside = false;
        run.Pass(5);
        run.party[2].alive = false;
        run.Pass(5);
        Check(run.facts.wipes == 0, "wipe: nor did one that walked out, whoever dies outside");
    }
}

void HelpAndEnd()
{
    Scene scene;
    scene.withPerson = scene.started = scene.botsIn = scene.userInside = scene.userFights = true;
    Check(WaitsFor(scene).help && WaitsFor(scene).what == Wait::None, "the party comes to a person that fights alone");
    scene.userNear = true;
    Check(!WaitsFor(scene).help, "beside it there is nothing to come to");
    scene.userFights = scene.userNear = false;
    scene.waited = SAY_SECONDS - 1;
    Check(WaitsFor(scene).what == Wait::Away && !WaitsFor(scene).say, "a person away is waited for, unsaid at first");
    scene.waited = SAY_SECONDS;
    Check(WaitsFor(scene).say, "then it is said");
    scene.userLeads = true;
    Check(WaitsFor(scene).what == Wait::None, "a person that goes first is followed");
    scene.started = false;
    Check(WaitsFor(scene).what == Wait::None, "behind a person that goes first there is no start to wait for");

    EndFacts facts;
    facts.withPerson = facts.userInside = facts.botInside = true;
    facts.now = 5000;
    facts.leaveSeconds = LEAVE_SECONDS;
    Check(AtEnd(facts).what == Finish::None, "a run goes on");
    facts.driverEnd = EndReason::Failed;
    Check(AtEnd(facts).what == Finish::None, "no failed run ends a party with a person");
    facts.wipesHere = 2;
    Check(AtEnd(facts).what == Finish::AskLeave, "after a second wipe the party asks");
    facts.driverEnd = EndReason::None;
    facts.lastBossDown = true;
    Check(AtEnd(facts).what == Finish::AskLeave, "the last boss alone does not end the driver's run");
    facts.userLeads = true;
    Check(AtEnd(facts).what == Finish::Follow, "the last boss ends a run the person led; the party stays with it");
    facts.userInside = facts.userAlive = false;
    Check(AtEnd(facts).what == Finish::Follow, "a ghost on its way back has not left");
    facts.userAlive = true;
    Check(AtEnd(facts).what == Finish::WalkOut, "the person out after the end: the bots walk out");
    facts.leavingSince = facts.now - LEAVE_SECONDS;
    Check(AtEnd(facts).what == Finish::End, "a way out ends at the bound");
    facts.leavingSince = facts.now - 1;
    facts.userInside = true;
    Check(AtEnd(facts).what == Finish::WalkOut, "a person that looks in again does not call the bots back");
    facts.userInside = false;
    facts.leavingSince = 0;
    facts.botInside = false;
    Check(AtEnd(facts).what == Finish::End && AtEnd(facts).reason == EndReason::Done, "all out: done");

    facts = {};
    facts.withPerson = facts.botInside = true;
    facts.leaveSeconds = LEAVE_SECONDS;
    facts.now = 5000;
    facts.awaySeconds = ASK_LEAVE_SECONDS - 1;
    Check(AtEnd(facts).what == Finish::None, "a person out in mid-run is waited for");
    facts.awaySeconds = LEAVE_SECONDS - 1;
    Check(AtEnd(facts).what == Finish::AskLeave, "the party asks, and waits up to the bound");
    facts.awaySeconds = LEAVE_SECONDS;
    Check(AtEnd(facts).what == Finish::WalkOut && AtEnd(facts).reason == EndReason::Cancelled,
          "a silent person is left at the bound");
    facts.userAlive = false;
    Check(AtEnd(facts).what == Finish::None, "a ghost is not, however long its way back");
    facts.userAlive = true;
    facts.saidWait = true;
    facts.awaySeconds = 100000;
    Check(AtEnd(facts).what == Finish::AskLeave, "one that said wait is left by no clock");
    facts.userInside = true;
    facts.saidWait = false;
    Check(AtEnd(facts).what == Finish::None, "nor is one inside");
    facts.userInside = false;
    facts.leaveWord = true;
    Check(AtEnd(facts).what == Finish::WalkOut && AtEnd(facts).reason == EndReason::Cancelled, "a word ends the run");
    facts.leaveWord = facts.userOnline = false;
    facts.saidWait = true;  // no word of a person that is gone
    facts.awaySeconds = LEAVE_SECONDS - 1;
    Check(AtEnd(facts).what == Finish::None, "a logout is waited for");
    facts.awaySeconds = LEAVE_SECONDS;
    Check(AtEnd(facts).what == Finish::WalkOut, "up to the bound");
}
}  // namespace

// Groups-3 GC10: the company's answer to a named dungeon
void Named()
{
    using CompanyRules::AimReply;
    Check(CompanyReply({{3, Answer::Level}, {4, Answer::Goes}}, 3) == AimReply::Set, "one willing bot makes the party");
    Check(CompanyReply({{3, Answer::Level}, {4, Answer::NoWay}}, 4) == AimReply::NoWay &&
              CompanyReply({{3, Answer::Level}, {4, Answer::NoWay}}, 3) == AimReply::Level,
          "with none the asked bot says its own reason");
    Check(CompanyReply({{3, Answer::NotThere}, {4, Answer::Level}}, 9) == AimReply::NotThere,
          "an asked bot that does not judge says the first one's");
    Check(CompanyReply({}, 3) == AimReply::NotThere, "no bot judges: not there");
}

// Groups-3 GC10: who waits at the meeting place, what its plan reads and when the person may name a dungeon again
void Meeting()
{
    using GroupPurposeRules::ALL_IN_STEP;
    using GroupPurposeRules::SET_OUT_STEP;
    Entry waits{true, Kind::Dungeon, State::Ready, 0, DUNGEON_MAP, 0, false, true, false};
    for (uint8_t const step : {uint8_t(0), SET_OUT_STEP})
    {
        waits.step = step;
        Check(MeetsWithPerson(waits) && PlannedState(waits) == State::Gathering, "it waits for its person outside");
    }
    Entry entry = waits;
    entry.personInside = true;
    Check(!MeetsWithPerson(entry) && GoesInWithPerson(entry) && PlannedState(entry) == State::Gathering,
          "the person inside ends the wait: it goes in");
    entry = waits;
    entry.goes = false;
    Check(!MeetsWithPerson(entry) && PlannedState(entry) == State::Ready, "one that stays outside walks nowhere");
    entry.state = State::Gathering;
    entry.step = 0;
    Check(!MeetsWithPerson(entry) && PlannedState(entry) == State::Ready, "nor while the others gather");
    entry.goes = true;
    Check(MeetsWithPerson(entry), "the willing gather");
    entry.state = State::Assembling;
    Check(!MeetsWithPerson(entry) && PlannedState(entry) == State::Assembling,
          "nobody walks while the seats are sought");
    entry = waits;
    entry.step = ALL_IN_STEP;
    Check(!MeetsWithPerson(entry), "no meeting once all were in");
    entry = waits;
    entry.botMap = DUNGEON_MAP;
    Check(!MeetsWithPerson(entry), "one inside walks to no meeting place");

    Purpose named;
    named.kind = Kind::Dungeon;
    named.origin = Kind::Company;
    Check(SeeksSeats(named) && NamesAgain(named, false, false), "named again while the seats are sought");
    named.state = State::Ready;
    Check(!SeeksSeats(named) && NamesAgain(named, false, false), "and while the party waits for the person");
    Check(!NamesAgain(named, true, false) && !NamesAgain(named, false, true), "not from inside, nor at the run's end");
    named.step = ALL_IN_STEP;
    Check(!NamesAgain(named, false, false), "not once all were in");
    Purpose bots;
    bots.kind = Kind::Dungeon;
    Check(!SeeksSeats(bots) && !NamesAgain(bots, false, false), "a dungeon bots chose is not the person's to name");
}

// The person's role by the bots' roles: every company of one person and one to four bots, each going or staying
void Seats()
{
    using AssemblyRules::Role;
    using AssemblyRules::RoleBit;
    uint8_t const tank = RoleBit(Role::Tank);
    uint8_t const healer = RoleBit(Role::Healer);
    uint8_t const damage = RoleBit(Role::Damage);
    auto const words = [](std::vector<AssemblyRules::Slot> const& slots)
    {
        std::string text;
        for (AssemblyRules::Slot const& slot : slots)
            text += slot.role == Role::Tank ? 't' : slot.role == Role::Healer ? 'h' : 'd';
        return text;
    };
    auto const party = [](uint8_t person, std::vector<uint8_t> const& bots, uint32_t staysMask = 0)
    {
        Party members = {Member{1, Who::Person, true}};
        members.front().roles = person;
        for (uint32_t i = 0; i < bots.size(); ++i)
        {
            Member bot{10 + i};
            bot.roles = bots[i];
            bot.goes = !(staysMask >> i & 1);
            members.push_back(bot);
        }
        return members;
    };

    struct Row
    {
        uint8_t person;
        std::vector<uint8_t> bots;
        uint32_t stays;
        char const* seats;
        char const* what;
    };
    for (Row const& row : std::vector<Row>{
             {tank, {healer, damage}, 0, "dd", "the user tanks: two damage dealers"},
             {tank, {damage, damage}, 0, "hd", "the user tanks beside damage: a healer and one more"},
             {healer, {damage, damage}, 0, "td", "the user heals: a tank and a damage dealer"},
             {damage, {damage, damage}, 0, "th", "the user deals damage: a tank and a healer"},
             {damage, {tank, healer}, 0, "dd", "the user deals damage beside both"},
             {tank, {tank, healer}, 0, "dd", "a second tank deals damage"},
             {healer, {tank, healer, damage}, 0, "d", "a second healer deals damage"},
             {damage, {tank}, 0, "hdd", "one bot: three seats"},
             {damage, {damage, damage, damage}, 0, "t", "surplus damage keeps its place: the tank comes first"},
             {damage, {damage, damage}, 2, "th", "a bot that stays outside keeps its place"},
             {damage, {tank, healer}, 1, "td", "the tank that stays outside leaves its role open"},
             {tank, {healer, damage, damage, damage}, 0, "", "five ask for nobody"},
             {tank, {healer, damage, damage, damage}, 8, "", "five with one outside ask for nobody"}})
    {
        std::string const seats = words(OpenSeats(party(row.person, row.bots, row.stays), 15, 21));
        Check(seats == row.seats, std::string("seats: ") + row.what + ": " + seats);
    }

    uint32_t parties = 0;
    uint32_t wrong = 0;
    std::vector<uint8_t> const kinds = {tank, healer, damage};
    for (uint8_t const person : kinds)
        for (uint32_t count = 1; count <= 4; ++count)
            for (uint32_t code = 0; code < (count == 1 ? 3u : count == 2 ? 9u : count == 3 ? 27u : 81u); ++code)
                for (uint32_t stays = 0; stays < (1u << count); ++stays)
                {
                    std::vector<uint8_t> bots;
                    for (uint32_t i = 0, rest = code; i < count; ++i, rest /= 3)
                        bots.push_back(kinds[rest % 3]);
                    Party const members = party(person, bots, stays);
                    std::vector<AssemblyRules::Slot> const seats = OpenSeats(members, 15, 21);
                    bool hasTank = person == tank;
                    bool hasHealer = person == healer;
                    for (uint32_t i = 0; i < count; ++i)
                        if (!(stays >> i & 1))
                        {
                            hasTank |= bots[i] == tank;
                            hasHealer |= bots[i] == healer;
                        }
                    uint32_t const room = 4 - count;
                    std::string const text = words(seats);
                    bool const ok =
                        seats.size() == room && (text.find('t') != std::string::npos) == (!hasTank && room > 0) &&
                        (text.find('h') != std::string::npos) == (!hasHealer && room > (hasTank ? 0u : 1u)) &&
                        std::all_of(seats.begin(), seats.end(), [](AssemblyRules::Slot const& slot)
                                    { return slot.minLevel == 15 && slot.maxLevel == 21 && !slot.member; });
                    ++parties;
                    wrong += ok ? 0 : 1;
                }
    std::cout << "seats: " << parties << " companies\n";
    Check(!wrong, "every company asks for its missing tank, healer and damage within its room: " +
                      std::to_string(wrong) + " wrong");
}

// GC16: the person's pace over distance, health, fight, map and time, and what the driver holds for it
void Pace()
{
    Owned run;
    run.AllIn();
    Check(run.Say(Heard::Go) == Refused::None, "pace: go");
    run.look.step = GroupPurposeRules::RUN_STEP;
    run.look.saySeconds = 5;
    run.look.readySeconds = 10;
    run.Pass(2);
    run.says.clear();
    auto const holds = [&run](bool bars) { return HoldsPull(run.facts, bars); };
    Check(!holds(true) && run.facts.user != 0, "pace: a person beside the party holds nothing");

    run.look.userNear = false;
    run.Pass(2);
    Check(run.facts.waits == Wait::Away && holds(false) && run.says.empty(), "pace: behind holds at once, unsaid");
    run.Pass(10);
    Check(run.says.size() == 1 && run.says[0].second == WAIT_FOR_YOU, "pace: said after its time");
    run.look.userNear = true;
    run.look.userLow = true;
    run.look.userEats = true;
    run.Pass(60);
    Check(run.facts.waits == Wait::Rest && holds(true) && !holds(false), "pace: a meal holds the pull, not the walk");
    Check(run.says.size() == 1, "pace: one stretch of waiting is said once");
    run.look.userEats = false;
    run.look.userBeside = true;
    run.Pass(9);
    Check(run.facts.waits == Wait::Rest, "pace: beside the tank it is not ready before its time");
    run.Pass(3);
    Check(run.facts.waits == Wait::None && !holds(true), "pace: low but beside the tank long enough is ready");

    run.look.userLow = run.look.userBeside = false;
    run.look.userFights = true;
    run.look.userNear = false;
    run.Pass();
    Check(run.facts.helps && holds(false) && run.facts.waits == Wait::None, "pace: a fight out of reach is helped");
    run.look.userNear = true;
    run.Pass(5);
    Check(run.facts.helps, "pace: the help lasts while the fight does");
    run.look.userFights = false;
    run.Pass();
    Check(!run.facts.helps && !holds(true), "pace: the fight over, the party goes on");

    run.says.clear();
    run.look.userInside = false;
    run.Pass(8);
    Check(run.facts.waits == Wait::Outside && holds(false) && run.says.size() == 1, "pace: outside is waited for");
    Check(DeadlineWaits(run.watch), "pace: the person online, the wait has no end");
    run.party[0].online = false;
    run.Pass();
    Check(DeadlineWaits(run.watch), "pace: a logout has its own bound, not the purpose's deadline");

    Check(!HoldsPull(Facts{}, true), "pace: bots alone are held by nothing");
}

// The one raise per death of a person in a dungeon party (GC17)
// Groups-4 GD2a: a bot told to "wait here" in the party's own questions
void Waiter()
{
    std::vector<uint32_t> inside;
    auto const standsIn = [&inside](uint32_t guid)
    { return std::find(inside.begin(), inside.end(), guid) != inside.end(); };
    {
        // One told to wait outside: nobody waits for it, freed it is missing as any other
        Owned run;
        auto const see = [&run, &standsIn]
        {
            run.look.botsIn = BotsIn(run.party, standsIn);
            run.look.livesInside = LivesInside(run.party, standsIn);
            run.Pass();
        };
        inside = {1, 3};
        run.party[2].waits = true;
        run.look.userInside = true;
        run.look.step = GroupPurposeRules::ALL_IN_STEP;
        see();
        Check(run.look.botsIn && run.look.livesInside && run.facts.waits == Wait::StartWord && !run.facts.held,
              "waits: the party inside waits for the person's word only");
        Check(DungeonCompanyRules::WaitsHere(run.facts, 5) && !DungeonCompanyRules::WaitsHere(run.facts, 3) &&
                  !DungeonCompanyRules::WaitsHere(run.facts, 0),
              "waits: the driver reads who waits, on any map");
        run.party[2].waits = false;
        see();
        Check(!DungeonCompanyRules::WaitsHere(run.facts, 5), "waits: freed, it is read as any other");
        Check(!run.look.botsIn && run.facts.waits == Wait::Members, "waits: freed, the bot is waited for again");
    }
    {
        // Everybody else dead: a wipe, whatever the waiting bot does; freed it is alive for the party again
        Fallen run;
        inside = {1, 3, 5};
        run.party[2].waits = true;
        run.party[0].alive = run.party[1].alive = false;
        run.look.livesInside = LivesInside(run.party, standsIn);
        run.look.botsIn = BotsIn(run.party, standsIn);
        run.Pass(2);
        Check(run.facts.wipes == 1 && !run.look.livesInside, "waits: alone alive among the dead, the party has wiped");
        run.party[2].waits = false;
        Check(LivesInside(run.party, standsIn), "waits: freed it lives for the party");
        run.party[2].waits = true;
        run.party[1].alive = true;
        Check(BotsIn(run.party, standsIn) && LivesInside(run.party, standsIn),
              "waits: after a wipe it is not missing either");
    }
    {
        // The tank that goes first: the party holds as at the person's "wait", and goes on when it is freed
        Fallen run;
        run.party[1].waits = true;
        run.Pass(100);
        Check(run.facts.held && !run.facts.mayStart && run.facts.first == 3 && run.facts.waits == Wait::Held &&
                  !run.facts.ends && run.look.word.run == Run::Go && run.says.empty(),
              "waits: the run holds for the tank that leads, without a word");
        run.look.userFights = true;
        run.look.userNear = false;
        run.Pass();
        Check(run.facts.held && !run.facts.helps, "waits: as at the word, it does not walk to the person's fight");
        run.look.userFights = false;
        run.look.userNear = true;
        run.party[1].waits = false;
        run.Pass();
        Check(!run.facts.held && run.facts.mayStart && run.facts.waits == Wait::None, "waits: freed, the run goes on");
        // A second tank bot leads nothing
        run.party.push_back({7, Who::RandomBot, false, true, true, true});
        run.party.back().waits = true;
        run.Pass();
        Check(!run.facts.held && run.facts.mayStart && run.facts.first == 3, "waits: a second tank bot holds nobody");
        // Nor does a tank bot behind a person that leads
        run.party[1].waits = true;
        run.Say(Heard::IllLead);
        run.Pass();
        Check(!run.facts.held && run.facts.first == 1, "waits: behind the person that leads no bot's wait holds");
    }
    {
        // Before the start: nothing is asked while the tank waits
        Owned run;
        run.party[1].waits = true;
        run.AllIn();
        run.look.userYards = 40.0f;
        run.Pass(100);
        Check(run.facts.held && !run.facts.mayStart && run.says.empty(),
              "waits: no start and no question before the tank is freed, though the person walks ahead");
        run.look.userYards = 0.0f;
        run.party[1].waits = false;
        run.Pass(2);
        Check(!run.facts.held && !run.facts.mayStart && run.Open() == WishKind::StartRun,
              "waits: freed, it asks for the start");
    }
}

void OneRaise()
{
    RaiseOffers offers;
    constexpr uint64_t PERSON = 1;
    constexpr uint64_t OTHER = 2;
    Check(!offers.Spent(PERSON, true), "raise: a person's first offer of a death is open");
    offers.Offered(PERSON);
    Check(offers.Spent(PERSON, true), "raise: an offer that reached it is the only one of this death");
    Check(!offers.Spent(OTHER, true), "raise: another member's is its own");
    Check(!offers.Spent(PERSON, false), "raise: outside a dungeon party with a person nothing is held back");
    offers.Offered(PERSON);
    offers.Died(PERSON);
    Check(!offers.Spent(PERSON, true), "raise: the next death has an offer of its own");
}

int main()
{
    int dungeons = 0;
    int starts = 0;
    int entries = 0;
    for (uint32_t seed = 1; seed <= 3000; ++seed)
        Play(seed, dungeons, starts, entries);
    std::cout << "played: " << dungeons << " dungeons, " << entries << " entries, " << starts << " starts\n";
    Check(dungeons > 500 && entries > 500 && starts > 100, "the generated orders reach dungeons, entries and starts");
    Waits(4001);
    BotsAlone(4002);
    Changes();
    Judged();
    Named();
    Meeting();
    Seats();
    Inside();
    FirstAndStart();
    EveryWord();
    int byWord = 0;
    int leaves = 0;
    int says = 0;
    for (uint32_t seed = 1; seed <= 3000; ++seed)
        Questions(seed, byWord, leaves, says);
    std::cout << "questions: " << says << " said, " << byWord << " starts, " << leaves << " left\n";
    Check(says > 3000 && byWord > 1000 && leaves > 300, "the generated words reach starts, waits and leaves");
    Lines();
    ReadyChecks();
    Owner();
    WayOut();
    AfterWipe();
    Waiter();
    OneRaise();
    HelpAndEnd();
    Pace();

    std::cout << "dungeon-company-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
