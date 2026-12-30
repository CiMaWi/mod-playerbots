/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the dungeon run's lifecycle rules (src/Bot/DungeonRunRules.h, dungeons WD9b). The invariants of
// plan section 3.8.3 are written first, apart from the rules they check (their own settled and resume predicates);
// table cases and a search over generated events (starts, ends, gones, prepares, cancels, passes with random facts,
// time jumps, restarts with restore passes; the seed is printed, argv[1] replays it) then look for a counterexample:
// 1. every run present at prepare is saved by the deadline (settled, unsettled or leaving); none stays preparing;
// 2. a run is saved settled only if it is settled at the save; a settled run pulled into a fight goes back to
//    preparing;
// 3. a run is saved at most once per stop;
// 4. prepare twice keeps the first deadline; cancel returns every run to running, deletes the rows and lifts the
//    holds; nothing ends;
// 5. no run starts while preparing or saved;
// 6. a stuck run does not hold the others: each settles on its own; the save waits for all settled or the deadline;
// 7. never resumed with a roster, map, instance, kill mask or version that differs from the row, or with a member
//    dead or outside;
// 8. a restore twice does nothing: the row goes at the verdict; a run-step purpose without a row is found only in the
//    first pass and judged no_record once, when its members are online or at the restore wait;
// 9. the restore grants and completes nothing: its only acts are the driver's start with carried progress and the
//    walk out;
// 10. no state without an exit: preparing ends at the deadline, saved at the shutdown or cancel, restoring at the
//     restore wait.
// PvE development WPE40 (a raid as a run) adds two over whole evenings of a raid, played against the purpose rules
// (GroupPurposeRules.h) and this book as GroupPurposeMgr wires them, with drivers that never start or never end, fights
// that never end, members who leave and members who never walk out (the bound on the tries is the driver's:
// mod-dungeon-clear's dc-wipe-rules selftest):
// 11. every raid ends, once, with a reason of its own, within its running time, its last fight and the walk out;
// 12. once its end is held nobody goes in and no run starts.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "DungeonRunRules.h"
#include "PartyRecord.h"

using namespace DungeonRunRules;
using GroupPurposeRules::RUN_STEP;
using PurposeEnd = GroupPurposeRules::EndReason;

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

constexpr std::uint64_t SEED = 0x9b0d1e5c2a7f4433ULL;
constexpr uint32_t WAIT = 300;

struct Invariant
{
    char const* name = "";
    int held = 0;
    int broken = 0;
    std::string first = "";
};

std::array<Invariant, 12> invariants = {{{"every run present at prepare is saved by the deadline"},
                                         {"saved settled only if settled at the save; a fight unsettles"},
                                         {"a run is saved at most once per stop"},
                                         {"prepare twice keeps the deadline; cancel restores running, rows, holds"},
                                         {"no run starts while preparing or saved"},
                                         {"a stuck run does not hold the others"},
                                         {"never resumed with a difference from the row"},
                                         {"a restore twice does nothing"},
                                         {"the restore grants and completes nothing"},
                                         {"no state without an exit"},
                                         {"every raid ends once, within its evening's bounds"},
                                         {"nobody goes in and no run starts after a raid's end is held"}}};

std::string context;

void Hold(size_t number, bool ok, std::string const& what)
{
    Invariant& entry = invariants[number - 1];
    if (ok)
    {
        ++entry.held;
        return;
    }
    if (!entry.broken++)
        entry.first = context + ": " + what;
}

// The oracles: the plan's predicates, written apart from the header
std::string OracleUnsettled(RunFacts const& facts, uint32_t map, uint32_t instance)
{
    bool offline = facts.members.empty();
    bool dead = false;
    bool outside = false;
    bool transfer = false;
    bool fight = false;
    for (MemberFacts const& member : facts.members)
    {
        offline |= !member.online;
        dead |= !member.alive;
        outside |= member.map != map || member.instance != instance;
        transfer |= member.transfer;
        fight |= member.combat;
    }
    if (offline)
        return "offline";
    if (dead)
        return "dead";
    if (outside)
        return "outside";
    if (transfer)
        return "transfer";
    if (fight)
        return "fight";
    if (facts.rollOpen)
        return "roll";
    if (facts.sequence || !facts.boundaryHolds)
        return "sequence";
    return "";
}

bool OracleResumable(Record const& record, RestoreFacts const& facts)
{
    if (record.kind != SaveKind::Settled || !facts.instanceAlive || !facts.driver || facts.version != record.version ||
        facts.killMask != record.killMask)
        return false;
    for (uint32_t const guid : record.members)
    {
        bool fine = false;
        for (RestoreMember const& member : facts.members)
            if (member.guid == guid)
                fine = member.online && member.alive && member.map == record.map && member.instance == record.instance;
        if (!fine)
            return false;
    }
    std::set<uint32_t> const a(record.members.begin(), record.members.end());
    std::set<uint32_t> const b(facts.roster.begin(), facts.roster.end());
    return a == b;
}

uint32_t MapOf(uint32_t asker) { return 30 + asker; }
uint32_t InstanceOf(uint32_t asker) { return 1000 + asker; }

std::vector<uint32_t> GuidsOf(uint32_t asker, uint32_t count)
{
    std::vector<uint32_t> guids;
    for (uint32_t i = 1; i <= count; ++i)
        guids.push_back(asker * 10 + i);
    return guids;
}

RunFacts Calm(uint32_t asker, uint32_t count = 5)
{
    RunFacts facts;
    for (uint32_t const guid : GuidsOf(asker, count))
        facts.members.push_back({guid, true, true, MapOf(asker), InstanceOf(asker), false, false});
    return facts;
}

Record Row(uint32_t asker, SaveKind kind = SaveKind::Settled, uint32_t count = 5)
{
    Record record;
    record.asker = asker;
    record.kind = kind;
    record.reason = kind == SaveKind::Unsettled ? "fight" : kind == SaveKind::Leaving ? "done" : "";
    record.map = MapOf(asker);
    record.instance = InstanceOf(asker);
    record.killMask = 0x5;
    record.members = GuidsOf(asker, count);
    record.version = 1;
    record.progress = "p" + std::to_string(asker);
    return record;
}

RestoreFacts Matching(Record const& record)
{
    RestoreFacts facts;
    for (uint32_t const guid : record.members)
        facts.members.push_back({guid, true, true, record.map, record.instance});
    facts.instanceAlive = true;
    facts.roster = record.members;
    facts.killMask = record.killMask;
    facts.driver = true;
    facts.version = record.version;
    return facts;
}

struct Parties
{
    PartyRecord::Records parties;
};

// The book with the party records it reads, kept as GroupPurposeMgr and DungeonRunMgr keep them
struct Book : Parties, DungeonRunRules::Book
{
    Book() : DungeonRunRules::Book(parties) {}

    bool Start(uint32_t asker, uint32_t map, uint32_t instance)
    {
        if (!DungeonRunRules::Book::Start(asker))
            return false;
        parties[asker].run = {map, instance};
        return true;
    }
    bool SetPerson(uint32_t asker, bool withPerson)
    {
        if (withPerson)
            parties[asker].persons.emplace();
        bool const holds = DungeonRunRules::Book::SetPerson(asker, withPerson);
        if (!withPerson)
            parties[asker].persons.reset();
        return holds;
    }
    bool End(uint32_t asker, PurposeEnd end)
    {
        return parties[asker].HoldRunEnd(end, 0) && DungeonRunRules::Book::End(asker);
    }
    bool Gone(uint32_t asker)
    {
        parties.erase(asker);
        return DungeonRunRules::Book::Gone(asker);
    }
    StartupResult Startup(uint32_t now, std::vector<Record> const& records, std::vector<PurposeFacts> const& purposes)
    {
        StartupResult const result = DungeonRunRules::Book::Startup(now, records, purposes);
        for (uint32_t const asker : result.login)
            if (Run const* run = Find(asker); run && !run->noRecord)
                parties[asker].run = {run->record.map, run->record.instance};
        return result;
    }
};

// A pass over a facts table (a run missing from it reads calm); restore facts from a table, else matching
PassResult Pass(Book& book, uint32_t now, std::map<uint32_t, RunFacts> const& runFacts = {},
                std::map<uint32_t, RestoreFacts> const& restoreFacts = {}, uint32_t wait = WAIT)
{
    return book.Pass(
        now,
        [&runFacts](uint32_t asker)
        {
            auto const it = runFacts.find(asker);
            return it == runFacts.end() ? Calm(asker) : it->second;
        },
        [&restoreFacts](uint32_t asker, Record const& record)
        {
            auto const it = restoreFacts.find(asker);
            return it == restoreFacts.end() ? Matching(record) : it->second;
        },
        wait);
}

State StateOf(Book const& book, uint32_t asker)
{
    Book::Run const* run = book.Find(asker);
    return run ? run->state : State::Running;
}

bool Has(std::vector<uint32_t> const& list, uint32_t value)
{
    return std::find(list.begin(), list.end(), value) != list.end();
}

Record const* Written(PassResult const& result, uint32_t asker)
{
    for (Record const& record : result.write)
        if (record.asker == asker)
            return &record;
    return nullptr;
}

// Invariant cases, one each, written before the code
void InvariantCases()
{
    context = "table";
    {
        Book book;
        book.Start(1, MapOf(1), InstanceOf(1));
        book.Start(2, MapOf(2), InstanceOf(2));
        book.Start(3, MapOf(3), InstanceOf(3));
        book.End(3, PurposeEnd::Done);
        book.Prepare(100, 10);
        std::map<uint32_t, RunFacts> facts = {{2, Calm(2)}};
        facts[2].members[0].combat = true;
        PassResult early = Pass(book, 105, facts);
        Check(!early.saved, "1: no save before the deadline while one is unsettled");
        PassResult late = Pass(book, 110, facts);
        Record const* one = Written(late, 1);
        Record const* two = Written(late, 2);
        Record const* three = Written(late, 3);
        Check(late.saved && one && two && three, "1: every run saved at the deadline");
        Check(one && one->kind == SaveKind::Settled && one->reason.empty(), "1: a settled run saved settled");
        Check(two && two->kind == SaveKind::Unsettled && two->reason == "fight", "1: a fighting run saved unsettled");
        Check(three && three->kind == SaveKind::Leaving && three->reason == "done", "1: a leaving run saved leaving");
        Check(StateOf(book, 1) == State::Saved && StateOf(book, 2) == State::Saved, "1: none stays preparing");
        Check(one && one->members == GuidsOf(1, 5) && one->map == MapOf(1) && one->instance == InstanceOf(1),
              "1: the record carries members, map and instance");
    }
    {
        Book book;
        book.Start(1, MapOf(1), InstanceOf(1));
        book.Start(2, MapOf(2), InstanceOf(2));
        book.Prepare(0, 20);
        std::map<uint32_t, RunFacts> facts = {{2, Calm(2)}};
        facts[2].members[1].map = 1;
        Pass(book, 1, facts);
        Check(StateOf(book, 1) == State::Settled, "2: a calm run settles");
        facts[1] = Calm(1);
        facts[1].members[4].combat = true;
        Pass(book, 2, facts);
        Check(StateOf(book, 1) == State::Preparing, "2: a settled run pulled into a fight goes back to preparing");
        facts.erase(2);
        PassResult saved = Pass(book, 3, facts);
        Check(!saved.saved, "2: no save while the fought run is unsettled");
        PassResult atDeadline = Pass(book, 20, facts);
        Record const* one = Written(atDeadline, 1);
        Check(one && one->kind == SaveKind::Unsettled && one->reason == "fight", "2: saved unsettled, not settled");
    }
    {
        Book book;
        book.Start(1, MapOf(1), InstanceOf(1));
        book.Prepare(0, 30);
        PassResult first = Pass(book, 1);
        PassResult second = Pass(book, 2);
        book.Prepare(3, 30);
        PassResult third = Pass(book, 4);
        Check(first.saved && first.write.size() == 1, "3: saved once");
        Check(!second.saved && second.write.empty() && third.write.empty(), "3: never a second time in the stop");
    }
    {
        Book book;
        book.Start(1, MapOf(1), InstanceOf(1));
        book.Start(2, MapOf(2), InstanceOf(2));
        PrepareResult first = book.Prepare(100, 60);
        PrepareResult again = book.Prepare(130, 600);
        Check(first.first && !again.first && again.deadline == 160 && book.Deadline() == 160,
              "4: prepare twice keeps the first deadline");
        Check(first.held.size() == 2 && again.held.empty(), "4: the holds are given once");
        Pass(book, 131);
        ReleaseResult cancel = book.Cancel();
        Check(cancel.deleteRows.size() == 2 && Has(cancel.deleteRows, 1) && Has(cancel.deleteRows, 2),
              "4: cancel deletes the written rows");
        Check(cancel.released.size() == 2 && book.MayStartRuns(), "4: cancel lifts the holds");
        Check(StateOf(book, 1) == State::Running && StateOf(book, 2) == State::Running && book.Runs().size() == 2,
              "4: every run back to running, nothing ends");
    }
    {
        Book book;
        book.Prepare(0, 5);
        Check(!book.Start(1, MapOf(1), InstanceOf(1)) && !book.MayStartRuns(), "5: no start while preparing");
        Pass(book, 0);
        Check(book.CurrentPhase() == Phase::Saved && !book.Start(1, MapOf(1), InstanceOf(1)),
              "5: no start while saved");
        book.Cancel();
        Check(book.Start(1, MapOf(1), InstanceOf(1)), "5: a start after the cancel");
        Book restore;
        restore.Startup(0, {Row(2)}, {{2, RUN_STEP, {}}});
        restore.Prepare(0, 10);
        PassResult held = Pass(restore, 1);
        Check(held.acts.empty() && StateOf(restore, 2) == State::Restoring, "5: no resume while preparing");
        restore.Cancel();
        PassResult resumed = Pass(restore, 2);
        Check(resumed.acts.size() == 1 && resumed.acts[0].act == Act::Resume, "5: the resume after the cancel");
    }
    {
        Book book;
        for (uint32_t asker = 1; asker <= 4; ++asker)
            book.Start(asker, MapOf(asker), InstanceOf(asker));
        book.Prepare(0, 50);
        std::map<uint32_t, RunFacts> facts = {{4, Calm(4)}};
        facts[4].sequence = true;
        for (uint32_t now = 1; now < 50; ++now)
            Check(!Pass(book, now, facts).saved, "6: the save waits for the stuck run");
        Check(StateOf(book, 1) == State::Settled && StateOf(book, 2) == State::Settled &&
                  StateOf(book, 3) == State::Settled && StateOf(book, 4) == State::Preparing,
              "6: each settles on its own");
        PassResult saved = Pass(book, 50, facts);
        Check(saved.saved && saved.write.size() == 4 && Written(saved, 4)->reason == "sequence",
              "6: the deadline saves all");
    }
    {
        Record const row = Row(1);
        std::vector<std::pair<std::string, RestoreFacts>> differences;
        RestoreFacts f = Matching(row);
        f.roster.push_back(99);
        differences.push_back({"roster", f});
        f = Matching(row);
        f.members[2].map = 7;
        differences.push_back({"map", f});
        f = Matching(row);
        f.members[2].instance = 7;
        differences.push_back({"instance", f});
        f = Matching(row);
        f.killMask = 0x7;
        differences.push_back({"kill mask", f});
        f = Matching(row);
        f.version = 2;
        differences.push_back({"version", f});
        f = Matching(row);
        f.driver = false;
        differences.push_back({"no driver", f});
        f = Matching(row);
        f.members[0].alive = false;
        differences.push_back({"dead", f});
        f = Matching(row);
        f.instanceAlive = false;
        differences.push_back({"instance gone", f});
        for (auto const& [what, facts] : differences)
            for (uint32_t waited : {0u, WAIT - 1, WAIT, WAIT + 50})
                Check(Judge(row, facts, waited, WAIT).verdict != Verdict::Resume, "7: never resumed with " + what);
        Check(Judge(row, Matching(row), 0, WAIT).verdict == Verdict::Resume, "7: resumed when all match");
        RestoreFacts reordered = Matching(row);
        std::reverse(reordered.roster.begin(), reordered.roster.end());
        Check(Judge(row, reordered, 0, WAIT).verdict == Verdict::Resume, "7: the roster is a set");
    }
    {
        Book book;
        std::vector<PurposeFacts> const purposes = {{1, RUN_STEP, {}}, {2, RUN_STEP, {}}, {3, RUN_STEP, GuidsOf(3, 5)}};
        StartupResult first = book.Startup(0, {Row(1), Row(2)}, purposes);
        StartupResult second = book.Startup(5, {Row(1), Row(2)}, purposes);
        Check(Has(first.login, 3) && book.Find(3) && book.Find(3)->noRecord, "8: no_record found in the first pass");
        Check(second.login.empty() && second.dropRows.empty(), "8: a second startup does nothing");
        std::map<uint32_t, RestoreFacts> facts = {{2, Matching(Row(2))}};
        facts[2].killMask = 0;
        PassResult verdicts = Pass(book, WAIT, {}, facts);
        PassResult again = Pass(book, WAIT + 1, {}, facts);
        Check(verdicts.acts.size() == 3 && again.acts.empty(), "8: a verdict once, then nothing");
        Check(!book.Find(2) && !book.Find(3) && book.Find(1) && StateOf(book, 1) == State::Running,
              "8: the row goes at the verdict");
    }
    {
        Book book;
        Record leaving = Row(3, SaveKind::Leaving);
        leaving.reason = "failed";
        book.Startup(0, {Row(1), Row(2, SaveKind::Unsettled), leaving},
                     {{1, 3, {}}, {2, 3, {}}, {3, 3, {}}, {4, 3, GuidsOf(4, 5)}});
        std::vector<RestoreAct> const acts = Pass(book, 1).acts;
        Check(acts.size() == 4, "9: four verdicts");
        for (RestoreAct const& act : acts)
        {
            Check(act.act == Act::Resume || act.act == Act::WalkOut, "9: only resume and walk out");
            if (act.act == Act::Resume)
                Check(act.asker == 1 && act.record.progress == "p1", "9: the resume carries the stored progress");
            if (act.asker == 3)
                Check(act.act == Act::WalkOut && act.reason == EndReason::None && act.storedEnd == PurposeEnd::Failed,
                      "9: a leaving row walks out with its stored end");
        }
    }
    {
        Book book;
        book.Start(1, MapOf(1), InstanceOf(1));
        book.Prepare(10, 3);
        std::map<uint32_t, RunFacts> facts = {{1, Calm(1)}};
        facts[1].members[0].online = false;
        Pass(book, 12, facts);
        Check(book.CurrentPhase() == Phase::Preparing, "10: preparing before the deadline");
        Pass(book, 13, facts);
        Check(book.CurrentPhase() == Phase::Saved, "10: preparing ends at the deadline");
        PassResult kept = Pass(book, 16, facts);
        Check(book.CurrentPhase() == Phase::Saved && kept.release.deleteRows.empty(), "10: saved within the seconds");
        PassResult expired = Pass(book, 17, facts);
        Check(book.CurrentPhase() == Phase::None && Has(expired.release.deleteRows, 1) &&
                  StateOf(book, 1) == State::Running,
              "10: saved ends without a shutdown, rows deleted");
        Book restore;
        restore.Startup(0, {Row(2)}, {{2, RUN_STEP, {}}});
        std::map<uint32_t, RestoreFacts> missing = {{2, Matching(Row(2))}};
        missing[2].members.pop_back();
        Check(Pass(restore, WAIT - 1, {}, missing).acts.empty(), "10: restoring waits");
        PassResult ended = Pass(restore, WAIT, {}, missing);
        Check(ended.acts.size() == 1 && ended.acts[0].reason == EndReason::MemberMissing && !restore.Find(2),
              "10: restoring ends at the restore wait");
    }
}

// The Do text's inputs at any moment
void TableCases()
{
    context = "table";
    {
        // prepare in each of the six states
        Book book;
        book.Startup(0, {Row(6)}, {{6, RUN_STEP, {}}});
        std::map<uint32_t, RestoreFacts> missing = {{6, Matching(Row(6))}};
        missing[6].members[0].online = false;
        for (uint32_t asker = 1; asker <= 3; ++asker)
            book.Start(asker, MapOf(asker), InstanceOf(asker));
        book.End(3, PurposeEnd::Done);
        PrepareResult prepared = book.Prepare(10, 100);
        Check(StateOf(book, 1) == State::Preparing && prepared.held.size() == 2, "prepare: running to preparing");
        Check(StateOf(book, 3) == State::Leaving && StateOf(book, 6) == State::Restoring,
              "prepare: leaving and restoring stay");
        std::map<uint32_t, RunFacts> facts = {{2, Calm(2)}};
        facts[2].rollOpen = true;
        Pass(book, 11, facts, missing);
        book.Prepare(12, 1);
        Check(StateOf(book, 1) == State::Settled && StateOf(book, 2) == State::Preparing && book.Deadline() == 110,
              "prepare: settled and preparing stay, the deadline too");
        PassResult saved = Pass(book, 110, facts, missing);
        Check(saved.saved && saved.write.size() == 3 && !Written(saved, 6), "prepare: a restoring run is not saved");
        book.Prepare(111, 0);
        Check(StateOf(book, 1) == State::Saved && book.CurrentPhase() == Phase::Saved, "prepare: saved stays");
        ReleaseResult cancel = book.Cancel();
        Check(!Has(cancel.deleteRows, 6) && StateOf(book, 6) == State::Restoring && StateOf(book, 3) == State::Leaving,
              "cancel: the restoring row stays, the leaving run stays leaving");
        Check(book.Cancel().deleteRows.empty() && book.Cancel().released.empty(), "cancel twice: nothing more");
        Check(StateOf(book, 1) == State::Running && StateOf(book, 2) == State::Running, "cancel: back to running");
    }
    {
        // a deadline of 0
        Book book;
        book.Start(1, MapOf(1), InstanceOf(1));
        book.Start(2, MapOf(2), InstanceOf(2));
        book.Prepare(50, 0);
        std::map<uint32_t, RunFacts> facts = {{2, Calm(2)}};
        facts[2].members[0].transfer = true;
        PassResult result = Pass(book, 50, facts);
        Check(result.saved && Written(result, 1)->kind == SaveKind::Settled && Written(result, 2)->reason == "transfer",
              "deadline 0: saved on the first pass, the unsettled one unsettled");
        Check(Pass(book, 50, facts).release.released.empty(), "deadline 0: saved within the same second");
        Check(Pass(book, 51, facts).release.released.size() == 2, "deadline 0: expires the next second");
    }
    {
        // no runs: saved at once
        Book book;
        book.Prepare(0, 300);
        Check(Pass(book, 0).saved && book.PhaseText(0) == "saved", "no runs: saved on the first pass");
        Book other;
        other.Start(1, MapOf(1), InstanceOf(1));
        other.Prepare(0, 300);
        std::map<uint32_t, RunFacts> facts = {{1, Calm(1)}};
        facts[1].members[0].alive = false;
        Pass(other, 10, facts);
        Check(other.PhaseText(10) == "preparing 290 s" && Book().PhaseText(0) == "none", "the console's phase text");
    }
    {
        // the run ends during the preparation, or its purpose ends
        Book book;
        for (uint32_t asker = 1; asker <= 3; ++asker)
            book.Start(asker, MapOf(asker), InstanceOf(asker));
        book.Prepare(0, 30);
        std::map<uint32_t, RunFacts> facts = {{1, Calm(1)}, {3, Calm(3)}};
        facts[1].members[0].combat = true;
        facts[3].members[0].combat = true;
        Pass(book, 1, facts);
        Check(book.End(1, PurposeEnd::Failed) && StateOf(book, 1) == State::Leaving, "a run end: to leaving");
        Check(!book.Gone(3) && !book.Find(3), "a purpose end: the run goes, no row");
        PassResult early = Pass(book, 2, facts);
        Check(!early.saved, "a leaving run holds the save");
        Check(!book.Gone(1), "all out: gone, nothing saved");
        PassResult saved = Pass(book, 3, facts);
        Check(saved.saved && saved.write.size() == 1 && Written(saved, 2), "the save after the leaving run went");
        Check(!book.End(2, PurposeEnd::Done) || StateOf(book, 2) == State::Saved, "a run end after the save: saved");
        Check(book.Gone(2), "a purpose end after the save: its row goes");
        Book late;
        late.Start(1, MapOf(1), InstanceOf(1));
        late.Prepare(0, 5);
        Pass(late, 0);
        late.End(1, PurposeEnd::Done);
        Check(StateOf(late, 1) == State::Saved, "an end after the save keeps the record");
        late.Cancel();
        Check(StateOf(late, 1) == State::Leaving, "a cancel after that end: leaving");
    }
    {
        // each unsettled reason once, each before the next
        RunFacts all = Calm(1);
        all.members[0].online = false;
        all.members[1].alive = false;
        all.members[2].map = 9;
        all.members[3].transfer = true;
        all.members[4].combat = true;
        all.rollOpen = true;
        all.sequence = true;
        std::array<std::string_view, 7> const order = {"offline", "dead", "outside", "transfer",
                                                       "fight",   "roll", "sequence"};
        for (std::string_view const word : order)
        {
            Unsettled const reason = FirstUnsettled(all, MapOf(1), InstanceOf(1));
            Check(UnsettledWord(reason) == word, std::string("unsettled order: ") + std::string(word));
            if (word == "offline")
                all.members[0].online = true;
            else if (word == "dead")
                all.members[1].alive = true;
            else if (word == "outside")
                all.members[2].map = MapOf(1);
            else if (word == "transfer")
                all.members[3].transfer = false;
            else if (word == "fight")
                all.members[4].combat = false;
            else if (word == "roll")
                all.rollOpen = false;
            else
                all.sequence = false;
        }
        Check(FirstUnsettled(all, MapOf(1), InstanceOf(1)) == Unsettled::None, "unsettled order: settled at last");
        all.boundaryHolds = false;
        Check(FirstUnsettled(all, MapOf(1), InstanceOf(1)) == Unsettled::Sequence, "a failed boundary is sequence");
        RunFacts other = Calm(1);
        other.members[3].instance = 4;
        Check(FirstUnsettled(other, MapOf(1), InstanceOf(1)) == Unsettled::Outside, "another instance is outside");
        Check(FirstUnsettled(RunFacts(), 1, 1) == Unsettled::Offline, "no members: offline");
        RunFacts acrossMembers = Calm(1);
        acrossMembers.members[0].alive = false;
        acrossMembers.members[4].online = false;
        Check(FirstUnsettled(acrossMembers, MapOf(1), InstanceOf(1)) == Unsettled::Offline,
              "any offline member before any dead one");
    }
    {
        // each restore reason once, each before the next
        Record const row = Row(1);
        RestoreFacts f = Matching(row);
        f.members.pop_back();
        f.members[0].alive = false;
        f.instanceAlive = false;
        f.members[1].map = 2;
        f.members[2].instance = 2;
        f.roster.pop_back();
        f.killMask = 0;
        f.version = 9;
        std::array<EndReason, 8> const order = {
            EndReason::MemberMissing, EndReason::MemberDead,    EndReason::InstanceGone,    EndReason::MemberOutside,
            EndReason::InstanceGone,  EndReason::RosterChanged, EndReason::ProgressChanged, EndReason::Version};
        for (size_t i = 0; i < order.size(); ++i)
        {
            Judgement const early = Judge(row, f, WAIT - 1, WAIT);
            Judgement const judged = Judge(row, f, WAIT, WAIT);
            Check(early.verdict == Verdict::Wait, "restore order: waits before the wait ends");
            Check(judged.verdict == Verdict::End && judged.reason == order[i],
                  "restore order " + std::to_string(i + 1) + ": " + std::string(EndWord(order[i])));
            switch (i)
            {
                case 0:
                    f.members.push_back({15, true, true, row.map, row.instance});
                    break;
                case 1:
                    f.members[0].alive = true;
                    break;
                case 2:
                    f.instanceAlive = true;
                    break;
                case 3:
                    f.members[1].map = row.map;
                    break;
                case 4:
                    f.members[2].instance = row.instance;
                    break;
                case 5:
                    f.roster = row.members;
                    break;
                case 6:
                    f.killMask = row.killMask;
                    break;
                default:
                    f.version = row.version;
                    break;
            }
        }
        Check(Judge(row, f, 0, WAIT).verdict == Verdict::Resume, "restore order: resumed at last");
        f.driver = false;
        Check(Judge(row, f, WAIT, WAIT).reason == EndReason::Version, "no driver hook: refused version");
    }
    {
        // a restore wait that ends with one member missing
        Record const unsettled = Row(1, SaveKind::Unsettled);
        Record const leaving = Row(2, SaveKind::Leaving);
        RestoreFacts lacking = Matching(unsettled);
        lacking.members.erase(lacking.members.begin() + 2);
        Check(Judge(unsettled, lacking, WAIT - 1, WAIT).verdict == Verdict::Wait, "unsettled: waits for the members");
        Judgement const ended = Judge(unsettled, lacking, WAIT, WAIT);
        Check(ended.verdict == Verdict::End && ended.reason == EndReason::Unsettled,
              "unsettled: the wait ends it unsettled");
        RestoreFacts outside = Matching(unsettled);
        outside.members[0].map = 1;
        Check(Judge(unsettled, outside, 0, WAIT).reason == EndReason::Unsettled, "unsettled: ends once all are online");
        RestoreFacts leavingLacking = Matching(leaving);
        leavingLacking.members[1].online = false;
        Check(Judge(leaving, leavingLacking, WAIT, WAIT).verdict == Verdict::EndAsStored,
              "leaving: the wait ends it as stored");
        Check(Judge(leaving, Matching(leaving), 0, WAIT).verdict == Verdict::EndAsStored, "leaving: at once");
        RestoreFacts settledLacking = Matching(Row(3));
        settledLacking.members[4].online = false;
        Check(Judge(Row(3), settledLacking, WAIT, WAIT).reason == EndReason::MemberMissing,
              "settled: member_missing at the wait");
        Check(Judge(Row(3), settledLacking, 0, 0).verdict == Verdict::End, "a restore wait of 0 judges at once");
    }
    {
        // the first pass's split
        Book book;
        Record bad = Row(4);
        bad.reason = "x";
        StartupResult start =
            book.Startup(0, {Row(1), Row(2), bad},
                         {{1, RUN_STEP, {}}, {3, RUN_STEP, GuidsOf(3, 5)}, {4, RUN_STEP, GuidsOf(4, 5)}, {5, 1, {}}});
        Check(Has(start.dropRows, 2) && Has(start.dropRows, 4) && start.dropRows.size() == 2,
              "startup: rows without a purpose or inadmissible go");
        Check(Has(start.login, 3) && Has(start.login, 4) && Has(start.login, 1) && !Has(start.login, 5) &&
                  book.Find(3)->noRecord && book.Find(4)->noRecord && !book.Find(1)->noRecord,
              "startup: no_record for run-step purposes without a row, members logged in");
        Check(StateOf(book, 1) == State::Restoring && !book.Find(5), "startup: a row restores; earlier steps alone");
    }
    {
        // Groups-3 GC19: a preparation with one run of a party with a person ends as if it were not there
        for (bool const leaving : {false, true})
        {
            Book alone;
            Book mixed;
            for (Book* const book : {&alone, &mixed})
                book->Start(1, MapOf(1), InstanceOf(1));
            mixed.Start(2, MapOf(2), InstanceOf(2));
            Check(!mixed.SetPerson(2, true) && !mixed.SetPerson(9, true), "person: no hold outside a preparation");
            if (leaving)
                mixed.End(2, GroupPurposeRules::EndReason::Done);
            RunFacts away = Calm(2);
            away.members[0].online = false;
            RunFacts fights = Calm(1);
            fights.members[0].combat = true;
            Check(alone.Prepare(100, 60).held == mixed.Prepare(100, 60).held, "person: its run is not held");
            Check(!Pass(alone, 101, {{1, fights}}).saved && !Pass(mixed, 101, {{1, fights}, {2, away}}).saved,
                  "person: the bots' run is waited for");
            PassResult const one = Pass(alone, 102);
            PassResult const two = Pass(mixed, 102, {{2, away}});
            Check(one.saved && two.saved && one.write.size() == 1 && two.write.size() == 1 && two.write[0].asker == 1,
                  "person: the save comes as soon, without its run");
            State const before = leaving ? State::Leaving : State::Running;
            Check(StateOf(mixed, 2) == before, "person: its run stays what it was");
            ReleaseResult const off = mixed.Cancel();
            Check(off.released == std::vector<uint32_t>{1} && off.deleteRows == std::vector<uint32_t>{1} &&
                      StateOf(mixed, 2) == before,
                  "person: a stop called off changes nothing for it");
        }
    }
    {
        // the person leaves or joins during the preparation: the bots' own run is held, the person's is not
        Book book;
        book.Start(1, MapOf(1), InstanceOf(1));
        book.SetPerson(1, true);
        book.Prepare(100, 60);
        Check(book.SetPerson(1, false) && StateOf(book, 1) == State::Preparing && !book.SetPerson(1, false),
              "person: gone in a preparation, the run is held");
        Check(book.SetPerson(1, true) && StateOf(book, 1) == State::Running, "person: back, the hold is lifted");
        PassResult const saved = Pass(book, 101);
        Check(saved.saved && saved.write.empty(), "person: alone it ends the preparation at once");
    }
    {
        // the save names the end the party's record holds: a person's party done after a failed run leaves done
        Book book;
        book.Start(1, MapOf(1), InstanceOf(1));
        book.SetPerson(1, true);
        Check(book.End(1, PurposeEnd::Failed) && !book.End(1, PurposeEnd::Done) && book.EndOf(1) == PurposeEnd::Done &&
                  StateOf(book, 1) == State::Leaving,
              "record: a done run after a failed one");
        book.SetPerson(1, false);
        book.Prepare(100, 0);
        PassResult const saved = Pass(book, 100);
        Check(saved.write.size() == 1 && saved.write[0].kind == SaveKind::Leaving && saved.write[0].reason == "done" &&
                  saved.write[0].map == MapOf(1) && saved.write[0].instance == InstanceOf(1),
              "record: the row has its end and its place");
        book.Cancel();
        Check(StateOf(book, 1) == State::Leaving, "record: called off, the party still leaves");
    }
    {
        // the asker's place in the party passes to another member (GroupPurposeMgr::PassDungeon): the run goes on
        Book book;
        book.Start(1, MapOf(1), InstanceOf(1));
        PartyRecord::Pass(book.parties, 1, 2);
        Check(!book.DungeonRunRules::Book::Gone(1) && book.Start(2, MapOf(2), InstanceOf(2)) &&
                  book.PlaceOf(2).instance == InstanceOf(2) && !book.PlaceOf(1).map,
              "record: passed on, the run is the new asker's");
        // passed on during the way out, the run is marked ended again and a stop saves it so
        Book out;
        out.Start(1, MapOf(1), InstanceOf(1));
        out.End(1, PurposeEnd::Failed);
        PartyRecord::Pass(out.parties, 1, 2);
        out.DungeonRunRules::Book::Gone(1);
        out.Start(2, MapOf(1), InstanceOf(1));
        Check(out.EndOf(2) == PurposeEnd::Failed && out.DungeonRunRules::Book::End(2) &&
                  StateOf(out, 2) == State::Leaving,
              "record: passed on during the way out, the new asker's run leaves");
        out.Prepare(100, 0);
        PassResult const leaves = Pass(out, 100);
        Check(
            leaves.write.size() == 1 && leaves.write[0].kind == SaveKind::Leaving && leaves.write[0].reason == "failed",
            "record: a stop then saves it as leaving, with its end");
        // a run that no stop saves has no place, and no purpose has one either
        book.Prepare(100, 60);
        Check(!book.Start(3, MapOf(3), InstanceOf(3)) && !book.PlaceOf(3).map && !book.PersonIn(3) &&
                  book.EndOf(3) == PurposeEnd::None,
              "record: an untracked run has no place");
        // after the stop the place comes back with the row
        Book next;
        next.Startup(0, {Row(1)}, {{1, RUN_STEP, {}}});
        PassResult const resumed = Pass(next, 1);
        next.Prepare(2, 0);
        PassResult const again = Pass(next, 2);
        Check(resumed.acts.size() == 1 && again.write.size() == 1 && again.write[0].kind == SaveKind::Settled &&
                  again.write[0].map == Row(1).map && again.write[0].instance == Row(1).instance,
              "record: a resumed run is saved again with its place");
    }
    {
        // after the stop: no verdict, a row goes, and the bots of a party that had set out log in
        Book book;
        StartupResult const start = book.Startup(0, {Row(1), Row(2)},
                                                 {{1, RUN_STEP, {}},
                                                  {2, RUN_STEP, {}, true},
                                                  {3, GroupPurposeRules::SET_OUT_STEP, {}, true},
                                                  {4, 0, {}, true}});
        Check(start.dropRows == std::vector<uint32_t>{2} && start.login == std::vector<uint32_t>{1} &&
                  start.waiting == std::vector<uint32_t>({2, 3}) && !book.Find(2),
              "person: nothing is restored, its bots log in");
    }
    {
        // a run-step purpose without a row: no verdict before its members are online (the walk out reaches only
        // members in the world), then no_record; at the latest at the restore wait; its end deletes no row
        Record noRow;
        noRow.asker = 7;
        noRow.members = GuidsOf(7, 5);
        Book book;
        book.Startup(0, {}, {{7, RUN_STEP, noRow.members}});
        std::map<uint32_t, RestoreFacts> late = {{7, Matching(noRow)}};
        late[7].members[2].online = false;
        Check(Pass(book, 1, {}, late).acts.empty() && StateOf(book, 7) == State::Restoring,
              "no_record: waits for its members");
        PassResult const ended = Pass(book, 2);
        Check(ended.acts.size() == 1 && ended.acts[0].act == Act::WalkOut &&
                  ended.acts[0].reason == EndReason::NoRecord && !book.Find(7),
              "no_record: ends once its members are online");
        Book bound;
        bound.Startup(0, {}, {{7, RUN_STEP, noRow.members}});
        Check(Pass(bound, WAIT - 1, {}, late).acts.empty(), "no_record: waits within the restore wait");
        PassResult const atWait = Pass(bound, WAIT, {}, late);
        Check(atWait.acts.size() == 1 && atWait.acts[0].reason == EndReason::NoRecord,
              "no_record: ends at the restore wait");
        Book gone;
        gone.Startup(0, {}, {{7, RUN_STEP, noRow.members}});
        Check(!gone.Gone(7) && !gone.Find(7), "no_record: its purpose's end deletes no row");
    }
    {
        // the record: members, kinds and reasons
        Check(FormatMembers({1, 22, 333}) == "1 22 333", "members: formatted");
        Check(ParseMembers("1 22 333") == std::vector<uint32_t>({1, 22, 333}), "members: parsed");
        Check(ParseMembers("  7\t8 ").has_value(), "members: spaces and tabs");
        for (std::string_view const bad : {"", "   ", "0", "1 0", "1 x", "1 -2", "+3", "1 1", "4294967296", "1.5"})
            Check(!ParseMembers(bad), "members: refuses '" + std::string(bad) + "'");
        std::string crowd;
        for (uint32_t const guid : GuidsOf(1, 41))
            crowd += std::to_string(guid) + ' ';
        Check(!ParseMembers(crowd), "members: refuses more than a raid");
        Check(FormatMembers({}).empty() && FormatMembers(GuidsOf(1, 41)).empty(), "members: format refuses");
        Check(FormatMembers({4294967295u, 4294967294u, 4294967293u, 4294967292u, 4294967291u}).size() <=
                  MAX_MEMBERS_CHARS,
              "members: five widest guids fit the column");
        for (std::string_view const word : END_WORDS)
            Check(word.size() <= MAX_REASON_CHARS && ParseEndReason(word).has_value() == !word.empty(),
                  "reason words fit and parse");
        Check(EndWord(EndReason::Refused) == "refused" && ParseEndReason("refused") == EndReason::Refused &&
                  EndWord(EndReason::Version) == "version",
              "reasons: a driver's refused resume has its own word, apart from version");
        Check(SaveKindWord(*ParseSaveKind(2)) == "leaving" && !ParseSaveKind(3), "kinds: stored numbers");
        Check(static_cast<int>(SaveKind::Settled) == 0 && static_cast<int>(SaveKind::Unsettled) == 1 &&
                  static_cast<int>(SaveKind::Leaving) == 2,
              "kinds: append only");
        Record noEnd = Row(1, SaveKind::Leaving);
        noEnd.reason = "";
        Record settledReason = Row(1);
        settledReason.reason = "fight";
        Check(Admissible(Row(1)) && Admissible(Row(1, SaveKind::Unsettled)) && Admissible(Row(1, SaveKind::Leaving)) &&
                  !Admissible(noEnd) && !Admissible(settledReason),
              "records: admissible by kind");
    }
}

struct Rng
{
    std::uint64_t state;

    uint32_t Next()
    {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<uint32_t>(state >> 32);
    }

    uint32_t Below(uint32_t bound) { return bound ? Next() % bound : 0; }
    uint32_t Range(uint32_t low, uint32_t high) { return low + Below(high - low + 1); }
    bool Chance(uint32_t perMille) { return Below(1000) < perMille; }
};

RunFacts RandomRunFacts(Rng& rng, uint32_t asker, uint32_t count)
{
    RunFacts facts = Calm(asker, count);
    if (rng.Chance(400))
        return facts;
    for (MemberFacts& member : facts.members)
    {
        member.online = !rng.Chance(40);
        member.alive = !rng.Chance(40);
        if (rng.Chance(40))
            member.map = 1;
        if (rng.Chance(20))
            member.instance = 7;
        member.transfer = rng.Chance(20);
        member.combat = rng.Chance(120);
    }
    facts.rollOpen = rng.Chance(50);
    facts.sequence = rng.Chance(70);
    facts.boundaryHolds = !rng.Chance(30);
    return facts;
}

RestoreFacts RandomRestoreFacts(Rng& rng, Record const& record, uint32_t waited)
{
    RestoreFacts facts = Matching(record);
    bool const lateLogin = waited < 3;
    facts.members.clear();
    for (uint32_t const guid : record.members)
    {
        if (rng.Chance(lateLogin ? 300 : 40))
            continue;
        RestoreMember member{guid, !rng.Chance(30), !rng.Chance(40), record.map, record.instance};
        if (rng.Chance(40))
            member.map = 1;
        if (rng.Chance(40))
            member.instance = 2;
        facts.members.push_back(member);
    }
    facts.instanceAlive = !rng.Chance(40);
    if (rng.Chance(40))
        facts.roster.push_back(999);
    if (rng.Chance(40) && !facts.roster.empty())
        facts.roster.erase(facts.roster.begin());
    if (rng.Chance(40))
        facts.killMask ^= 0x2;
    facts.driver = !rng.Chance(30);
    if (rng.Chance(30))
        facts.version = static_cast<uint8_t>(record.version + 1);
    return facts;
}

// A search over generated event sequences, with restarts that load what the save wrote
void Search(std::uint64_t seed)
{
    Rng rng{seed};
    int saves = 0;
    int restarts = 0;
    int resumes = 0;
    for (int sequence = 0; sequence < 3000; ++sequence)
    {
        std::optional<Book> server(std::in_place);  // a restart begins it anew
        Book& book = *server;
        uint32_t now = rng.Range(0, 1000);
        std::map<uint32_t, uint32_t> counts;         // members per live run
        std::set<uint32_t> present;                  // runs present at the stop's prepare and still there
        std::map<uint32_t, int> savesThisStop;       // writes per asker in this stop
        std::map<uint32_t, Record> rowsWritten;      // rows written in this stop and not deleted
        std::map<uint32_t, std::string> progressOf;  // restoring rows' progress
        std::set<uint32_t> judged;                   // askers with a verdict since the start
        uint32_t restoreSince = 0;
        uint32_t savedAt = 0;
        uint32_t seconds = 0;
        bool restored = false;
        for (int event = 0; event < 60; ++event)
        {
            context = "seed " + std::to_string(seed) + " sequence " + std::to_string(sequence) + " event " +
                      std::to_string(event);
            uint32_t const asker = rng.Range(1, 5);
            uint32_t const pick = rng.Below(100);
            if (pick < 18)
            {
                bool const may = book.MayStartRuns();
                bool const had = book.Find(asker) != nullptr;
                bool const started = book.Start(asker, MapOf(asker), InstanceOf(asker));
                Hold(5, may || !started, "a start while preparing or saved");
                if (started && !had)
                    counts[asker] = rng.Range(1, 5);
            }
            else if (pick < 24)
                book.End(asker, rng.Chance(500) ? PurposeEnd::Done : PurposeEnd::Failed);
            else if (pick < 29)
            {
                bool const row = book.Gone(asker);
                Hold(8, row == (rowsWritten.count(asker) > 0 || progressOf.count(asker) > 0),
                     "a purpose end's row answer differs from the rows stored");
                rowsWritten.erase(asker);
                progressOf.erase(asker);
                present.erase(asker);
                counts.erase(asker);
            }
            else if (pick < 38)
            {
                Phase const before = book.CurrentPhase();
                uint32_t const deadlineBefore = book.Deadline();
                PrepareResult const prepared = book.Prepare(now, rng.Range(0, 8));
                if (before == Phase::None)
                {
                    seconds = prepared.deadline - now;
                    savesThisStop.clear();
                    present.clear();
                    for (auto const& [run, info] : book.Runs())
                        if (info.state == State::Preparing || info.state == State::Leaving)
                            present.insert(run);
                }
                else
                    Hold(4, !prepared.first && book.Deadline() == deadlineBefore,
                         "a second prepare moved the deadline");
            }
            else if (pick < 43)
            {
                size_t const runsBefore = book.Runs().size();
                Phase const before = book.CurrentPhase();
                ReleaseResult const cancel = book.Cancel();
                std::set<uint32_t> const deleted(cancel.deleteRows.begin(), cancel.deleteRows.end());
                std::set<uint32_t> rows;
                for (auto const& [run, record] : rowsWritten)
                    rows.insert(run);
                bool restoredRunning = true;
                for (auto const& [run, info] : book.Runs())
                    restoredRunning = restoredRunning && info.state != State::Preparing &&
                                      info.state != State::Settled && info.state != State::Saved;
                if (before != Phase::None)
                    Hold(4,
                         book.MayStartRuns() && restoredRunning && deleted == rows && book.Runs().size() == runsBefore,
                         "cancel left a run held, a row, or ended one");
                rowsWritten.clear();
                present.clear();
            }
            else if (pick < 46 && book.CurrentPhase() == Phase::Saved && rng.Chance(500))
            {
                // the shutdown: what the save wrote is loaded at the next start
                std::vector<Record> records;
                for (auto const& [run, written] : rowsWritten)
                {
                    Record record = written;
                    record.killMask = rng.Below(8);
                    record.version = 1;
                    record.progress = "progress " + std::to_string(rng.Next());
                    records.push_back(record);
                }
                std::vector<PurposeFacts> purposes;
                for (Record const& record : records)
                    if (!rng.Chance(150))
                        purposes.push_back({record.asker, RUN_STEP, {}});
                purposes.push_back({6, RUN_STEP, GuidsOf(6, 5)});
                server.emplace();
                now += rng.Range(1, 60);
                restoreSince = now;
                StartupResult const start = book.Startup(now, records, purposes);
                StartupResult const second = book.Startup(now, records, purposes);
                Hold(8, second.login.empty() && second.dropRows.empty(), "a second startup acted");
                progressOf.clear();
                rowsWritten.clear();
                present.clear();
                judged.clear();
                for (Record const& record : records)
                    if (book.Find(record.asker))
                        progressOf[record.asker] = record.progress;
                Book::Run const* const noRecord = book.Find(6);
                Hold(8, noRecord && noRecord->noRecord && noRecord->state == State::Restoring && Has(start.login, 6),
                     "a purpose without a row did not wait for its members");
                counts.clear();
                for (Record const& record : records)
                    counts[record.asker] = static_cast<uint32_t>(record.members.size());
                restored = true;
                ++restarts;
            }
            else
            {
                now += rng.Chance(100) ? rng.Range(4, 400) : rng.Range(0, 2);
                uint32_t const wait = rng.Chance(500) ? 0 : rng.Range(1, 6);
                std::map<uint32_t, RunFacts> runFacts;
                for (auto const& [run, info] : book.Runs())
                    if (info.state != State::Restoring)
                        runFacts[run] = RandomRunFacts(rng, run, counts.count(run) ? counts[run] : 1);
                std::map<uint32_t, RestoreFacts> restoreFacts;
                uint32_t const waited = now - restoreSince;
                for (auto const& [run, info] : book.Runs())
                    if (info.state == State::Restoring)
                        restoreFacts[run] =
                            rng.Chance(500) ? Matching(info.record) : RandomRestoreFacts(rng, info.record, waited);

                Phase const before = book.CurrentPhase();
                uint32_t const deadline = book.Deadline();
                std::map<uint32_t, State> statesBefore;
                for (auto const& [run, info] : book.Runs())
                    statesBefore[run] = info.state;
                PassResult const result = Pass(book, now, runFacts, restoreFacts, wait);

                if (before == Phase::Preparing)
                {
                    bool allSettled = true;
                    for (auto const& [run, state] : statesBefore)
                    {
                        if (state == State::Leaving)
                            allSettled = false;
                        if (state == State::Preparing || state == State::Settled)
                            allSettled =
                                allSettled && OracleUnsettled(runFacts[run], MapOf(run), InstanceOf(run)).empty();
                    }
                    Hold(6, result.saved == (allSettled || now >= deadline),
                         "the save neither waited for all settled nor came at the deadline");
                    Hold(10, now < deadline || book.CurrentPhase() == Phase::Saved, "preparing past the deadline");
                    if (!result.saved)
                        for (auto const& [run, info] : book.Runs())
                            if (info.state == State::Preparing || info.state == State::Settled)
                                Hold(6,
                                     (info.state == State::Settled) ==
                                         OracleUnsettled(runFacts[run], MapOf(run), InstanceOf(run)).empty(),
                                     "a run did not settle on its own facts");
                    if (result.saved)
                    {
                        ++saves;
                        savedAt = now;
                        std::set<uint32_t> written;
                        for (Record const& record : result.write)
                        {
                            written.insert(record.asker);
                            rowsWritten[record.asker] = record;
                            Hold(3, ++savesThisStop[record.asker] == 1, "saved twice in one stop");
                            std::string const oracle =
                                OracleUnsettled(runFacts[record.asker], MapOf(record.asker), InstanceOf(record.asker));
                            if (record.kind == SaveKind::Settled)
                                Hold(2, oracle.empty(), "saved settled while unsettled: " + oracle);
                            else if (record.kind == SaveKind::Unsettled)
                                Hold(2, !oracle.empty() && record.reason == oracle, "unsettled with a wrong reason");
                        }
                        for (uint32_t const run : present)
                            Hold(1, written.count(run) > 0, "a run present at prepare was not saved");
                        for (auto const& [run, info] : book.Runs())
                            Hold(1, info.state != State::Preparing && info.state != State::Settled,
                                 "a run stayed preparing after the save");
                    }
                }
                else
                {
                    Hold(3, result.write.empty(), "a write outside the preparation");
                    if (before == Phase::Saved)
                    {
                        bool const expired = now > savedAt && now - savedAt > seconds;
                        Hold(10, expired == (book.CurrentPhase() == Phase::None), "saved did not end at its expiry");
                        if (expired)
                        {
                            std::set<uint32_t> const deleted(result.release.deleteRows.begin(),
                                                             result.release.deleteRows.end());
                            std::set<uint32_t> rows;
                            for (auto const& [run, record] : rowsWritten)
                                rows.insert(run);
                            Hold(4, deleted == rows, "the expiry did not delete the rows");
                            rowsWritten.clear();
                            present.clear();
                        }
                    }
                }

                for (RestoreAct const& act : result.acts)
                {
                    Hold(8, judged.insert(act.asker).second && !book.Find(act.asker) == (act.act == Act::WalkOut),
                         "a second verdict, or a row kept past its verdict");
                    Hold(9, act.act == Act::Resume || act.act == Act::WalkOut, "an act outside resume and walk out");
                    if (act.asker == 6)
                    {
                        Hold(9, act.act == Act::WalkOut && act.reason == EndReason::NoRecord,
                             "a purpose without a row ended other than no_record");
                        Hold(8, waited >= wait || AllOnline(GuidsOf(6, 5), restoreFacts[6]),
                             "no_record judged before its members were online");
                    }
                    std::string const stored = progressOf.count(act.asker) ? progressOf[act.asker] : "";
                    progressOf.erase(act.asker);
                    if (act.act != Act::Resume)
                        continue;
                    ++resumes;
                    Hold(5, book.CurrentPhase() == Phase::None, "resumed while preparing or saved");
                    Hold(7, OracleResumable(act.record, restoreFacts[act.asker]), "resumed with a difference");
                    Hold(9, act.record.progress == stored, "the resume changed progress");
                }
                if (restored && book.CurrentPhase() == Phase::None && now - restoreSince >= wait)
                    for (auto const& [run, info] : book.Runs())
                        Hold(10, info.state != State::Restoring, "restoring past the restore wait");
            }
        }
    }
    std::cout << "search: " << saves << " saves, " << restarts << " restarts, " << resumes << " resumes\n";
    Check(saves > 2000 && restarts > 200 && resumes > 50, "the search reached saves, restarts and resumes");
}

// WPE43: a stop during a raid: a run of forty is saved, its row's text holds the longest guids, and it resumes once all
// are back; one missing at the wait ends it member_missing. A row of more than forty is none
void RaidStop()
{
    std::vector<uint32_t> members;
    for (uint32_t i = 0; i < 40; ++i)
        members.push_back(4294967295u - i);

    Book book;
    Check(book.Start(1, 409, 7) && book.Prepare(100, 60).held.size() == 1, "raid: the stop holds the run");
    RunFacts inside;
    for (uint32_t const guid : members)
        inside.members.push_back({guid, true, true, 409, 7, false, false});
    RunFacts fighting = inside;
    fighting.members[39].combat = true;
    Check(!Pass(book, 101, {{1, fighting}}).saved, "raid: the fortieth member's fight holds the save");
    PassResult const saved = Pass(book, 102, {{1, inside}});
    Record const* written = Written(saved, 1);
    Check(written && written->kind == SaveKind::Settled && written->members == members, "raid: forty members saved");
    if (!written)
        return;
    std::string const text = FormatMembers(written->members);
    Check(text.size() == MAX_MEMBERS_CHARS - 1 && ParseMembers(text) == members && Admissible(*written),
          "raid: the longest row comes back");

    Record record = *written;
    record.members = *ParseMembers(text);
    for (bool const all : {true, false})
    {
        Book next;
        StartupResult const start = next.Startup(200, {record}, {{1, RUN_STEP, members}});
        Check(start.dropRows.empty() && Has(start.login, 1) && StateOf(next, 1) == State::Restoring,
              "raid: its row restores");
        RestoreFacts lacking = Matching(record);
        lacking.members[39].online = false;
        Check(Pass(next, 201, {}, {{1, lacking}}).acts.empty(), "raid: it waits for the fortieth member");
        PassResult const pass = all ? Pass(next, 202) : Pass(next, 200 + WAIT, {}, {{1, lacking}});
        Check(pass.acts.size() == 1 && (all ? pass.acts[0].act == Act::Resume && StateOf(next, 1) == State::Running
                                            : pass.acts[0].reason == EndReason::MemberMissing),
              all ? "raid: it resumes" : "raid: a member missing at the wait ends it");
    }

    record.members.push_back(1);
    Check(FormatMembers(record.members).empty() && !Admissible(record), "raid: more than forty are no row");
}

// WPE40: whole evenings of a raid, in GroupPurposeMgr::Update's order: the driver's run end, the held ends, the
// set-out, the way in, the raids' own ends, then the driver's start. A pass comes every 1 to 20 s
void RaidEvenings(std::uint64_t seed)
{
    constexpr uint32_t SIZE = 40;
    constexpr uint32_t LEAST = 36;
    constexpr uint32_t ENTRY_SECONDS = 1800;
    constexpr uint32_t LEAVE_SECONDS = 900;
    constexpr uint32_t STEP_SECONDS = 20;
    constexpr uint32_t ASKER = 1;
    constexpr uint32_t GROUP = 9;
    Rng rng{seed ^ 0x40ULL};
    std::map<PurposeEnd, int> ends;
    int endedInFight = 0;
    int closedWayIn = 0;
    for (int evening = 0; evening < 4000; ++evening)
    {
        context = "evening " + std::to_string(evening);
        uint32_t now = rng.Range(1000, 5000);
        GroupPurposeRules::Book purposes;
        Book runs;
        GroupPurposeRules::Purpose raid;
        raid.asker = ASKER;
        raid.group = GROUP;
        raid.kind = GroupPurposeRules::Kind::Raid;
        raid.target = 48;
        raid.state = GroupPurposeRules::State::Gathering;
        raid.deadline = now + 600;
        purposes.Set(raid, now);
        purposes.Move(ASKER, GroupPurposeRules::State::Ready);
        purposes.HandOver(ASKER, now + GroupPurposeRules::RAID_RUN_SECONDS, now);

        // The evening's nature: what never happens and how long the rest takes
        bool const neverStarts = rng.Chance(100);
        bool const straggler = rng.Chance(100);                              // one member never gets in
        bool const endlessFight = rng.Chance(100);                           // once begun, a fight never ends
        bool const neverOut = rng.Chance(100);                               // a member never finds the way out
        uint32_t const leavers = rng.Chance(300) ? rng.Range(1, 8) : 0;      // per mille of the passes
        uint32_t const runEnd = rng.Chance(500) ? rng.Range(60, 14000) : 0;  // seconds of running; 0: never
        PurposeEnd const driverEnd = std::array{PurposeEnd::Done, PurposeEnd::Stuck, PurposeEnd::Failed}[rng.Below(3)];

        uint32_t members = SIZE;
        uint32_t inside = 0;
        uint32_t setOutAt = 0;
        uint32_t boundFrom = now;  // the running time counts from Ready, anew from the start
        uint32_t startedAt = 0;
        bool fighting = false;
        bool driver = false;
        PurposeEnd held = PurposeEnd::None;
        uint32_t heldAt = 0;
        int ended = 0;
        PurposeEnd reason = PurposeEnd::None;

        auto const hold = [&](PurposeEnd end)
        {
            if (held != PurposeEnd::None)
                return false;
            held = end;
            heldAt = now;
            return true;
        };
        auto const endRaid = [&](PurposeEnd end)
        {
            if (!hold(end))
                return;
            closedWayIn += purposes.CloseWayIn(ASKER);
            endedInFight += fighting;
            runs.End(ASKER, end);
            driver = false;
        };
        for (int guard = 0; guard < 100000 && purposes.ByAsker(ASKER); ++guard)
        {
            now += rng.Range(1, STEP_SECONDS);
            // The world: members leave, fights come and go, the held raid's members walk out
            if (leavers && members > 2 && rng.Chance(leavers))
            {
                --members;
                inside = std::min(inside, members);
            }
            fighting = inside && (fighting ? endlessFight || rng.Chance(800) : driver && rng.Chance(200));
            if (held != PurposeEnd::None && !fighting && inside > (neverOut ? 1u : 0u) && rng.Chance(500))
                --inside;

            uint32_t const insideBefore = inside;
            if (driver && runEnd && now - startedAt >= runEnd)
            {
                driver = false;
                Check(GroupPurposeRules::TakesRunEnd(purposes.ByAsker(ASKER)->kind), "a raid hears its driver");
                if (hold(driverEnd))
                    runs.End(ASKER, driverEnd);
            }
            if (held != PurposeEnd::None &&
                GroupPurposeRules::EndsHeldRun(inside || fighting, heldAt, now, LEAVE_SECONDS))
            {
                ended += purposes.End(ASKER, held).has_value();
                reason = held;
                runs.Gone(ASKER);
                break;
            }
            if (!purposes.WaitingToSetOut().empty() && rng.Chance(20) && purposes.SetOut(ASKER))
                setOutAt = now;
            if (!purposes.SetOutDungeons().empty())
            {
                if (inside < members - (straggler ? 1 : 0))
                    inside = std::min(members - (straggler ? 1 : 0), inside + rng.Below(4));
                if (inside == members)
                    purposes.AllIn(ASKER);
                else if (GroupPurposeRules::EntryBoundPassed(GroupPurposeRules::SET_OUT_STEP, setOutAt, now,
                                                             ENTRY_SECONDS))
                    endRaid(PurposeEnd::NeverIn);
            }
            for (uint32_t const asker : purposes.ReadyRaids())
                if (held == PurposeEnd::None)
                    if (PurposeEnd const end = GroupPurposeRules::RaidEnds(
                            members, LEAST, purposes.ByAsker(asker)->deadline, now, fighting);
                        end != PurposeEnd::None)
                        endRaid(end);
            bool const wasHeld = held != PurposeEnd::None;
            bool started = false;
            if (!neverStarts && purposes.ByAsker(ASKER)->step == GroupPurposeRules::ALL_IN_STEP && rng.Chance(300))
                started = purposes.RunStarted(ASKER, now + GroupPurposeRules::RAID_RUN_SECONDS);
            if (started)
            {
                Check(runs.Start(ASKER, 409, 7), "the started run is tracked");
                driver = true;
                startedAt = boundFrom = now;
            }
            if (wasHeld)
                Hold(12, !started && inside <= insideBefore && purposes.SetOutDungeons().empty(),
                     "a start or an entry after the end");
            Hold(11,
                 now <= boundFrom + GroupPurposeRules::RAID_RUN_SECONDS + GroupPurposeRules::RAID_LAST_FIGHT_SECONDS +
                            LEAVE_SECONDS + 3 * STEP_SECONDS,
                 "still there past its evening");
        }
        Hold(11, ended == 1 && !purposes.ByAsker(ASKER) && !runs.Find(ASKER) && reason != PurposeEnd::None,
             "not ended once");
        ++ends[reason];
    }
    std::cout << "raid evenings:";
    for (auto const& [end, count] : ends)
        std::cout << " " << GroupPurposeRules::EndWord(end) << " " << count;
    std::cout << "; ended in a fight " << endedInFight << ", before the run " << closedWayIn << "\n";
    for (PurposeEnd const end : {PurposeEnd::Done, PurposeEnd::Failed, PurposeEnd::Stuck, PurposeEnd::Deadline,
                                 PurposeEnd::TooFew, PurposeEnd::NeverIn})
        Check(ends[end] > 20, "the evenings reached the end " + std::string(GroupPurposeRules::EndWord(end)));
    Check(endedInFight > 5 && closedWayIn > 50, "the evenings reached an endless fight and an end before the run");
}
}  // namespace

int main(int argc, char** argv)
{
    std::uint64_t seed = SEED;
    if (argc > 1)
        seed = std::strtoull(argv[1], nullptr, 0);

    InvariantCases();
    TableCases();
    Search(seed);
    RaidStop();
    RaidEvenings(seed);

    std::ostringstream hex;
    hex << std::hex << seed;
    for (size_t i = 0; i < invariants.size(); ++i)
    {
        Invariant const& entry = invariants[i];
        std::cout << "invariant " << i + 1 << " (" << entry.name << "): held over " << entry.held
                  << " generated checks";
        if (entry.broken)
            std::cout << ", broken in " << entry.broken << "; first: " << entry.first;
        std::cout << "\n";
        Check(!entry.broken, std::string("invariant ") + entry.name + " (search seed 0x" + hex.str() + ")");
        Check(entry.held > 0, std::string("invariant ") + entry.name + " exercised by the search");
    }

    std::cout << "dungeon-run: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
