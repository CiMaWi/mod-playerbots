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
// Then the plan's single answers by name.

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <set>
#include <string>
#include <vector>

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
                                    dice.Below(9) ? 5u : 6u};
            places.push_back({place, false, dice.Coin(), dice.Coin()});
            today.push_back(place);
        }
        uint32_t const group = dice.Below(5) ? GROUP : 0;
        Check(AllIn(false, group, map, places) == GroupPurposeRules::AllInside(group, map, today),
              "6: bots alone are all in as before" + at);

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

    uint8_t const step = GroupPurposeRules::SET_OUT_STEP;
    Check(!EntryBoundEnds(true, step, 1000, 0, 90000, ENTRY_SECONDS) &&
              !EntryBoundEnds(true, step, 1000, 5000, 5000 + ENTRY_SECONDS - 1, ENTRY_SECONDS) &&
              EntryBoundEnds(true, step, 1000, 5000, 5000 + ENTRY_SECONDS, ENTRY_SECONDS),
          "the entry bound counts from the person's entry");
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
    facts.leavingSince = 0;
    facts.botInside = false;
    Check(AtEnd(facts).what == Finish::End && AtEnd(facts).reason == EndReason::Done, "all out: done");

    facts = {};
    facts.withPerson = facts.botInside = true;
    facts.leaveSeconds = LEAVE_SECONDS;
    facts.now = 5000;
    facts.awaySeconds = ASK_LEAVE_SECONDS - 1;
    Check(AtEnd(facts).what == Finish::None, "a person out in mid-run is waited for");
    facts.awaySeconds = 100000;
    Check(AtEnd(facts).what == Finish::AskLeave, "the party asks, and leaves by no clock");
    facts.leaveWord = true;
    Check(AtEnd(facts).what == Finish::WalkOut && AtEnd(facts).reason == EndReason::Cancelled, "a word ends the run");
    facts.leaveWord = facts.userOnline = false;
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
    HelpAndEnd();

    std::cout << "dungeon-company-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
