/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the book of failures (consolidation-4 CN24a1): a case per cell of the cause table, written out
// here a second time; the user's answers CN.58 to CN.63; the repeats, the early ends, the eviction, game times around
// 2^32 ms, and that a bot whose every order fails on the spot runs out of offers.

#include <cstdio>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

#include "FailureBook.h"

namespace
{
using namespace Planner::FailureBook;
namespace EliteQuest = Planner::EliteQuest;

constexpr std::uint64_t MINUTE = 60 * 1000;
constexpr std::uint8_t LEVEL = 30;
constexpr std::uint32_t QUEST = 77;
constexpr std::uint32_t OTHER_QUEST = 78;
constexpr std::uint64_t PRICE = 5000;
constexpr Fight FIGHT{3000, LEVEL};
constexpr EliteQuest::Party WEAK{2000, 0, LEVEL, 2};
constexpr EliteQuest::Party STRONG{3000, 0, LEVEL, 2};
constexpr std::uint64_t GIVER = 0xF130000100000005ULL;
constexpr std::uint64_t WRAP = 1ULL << 32;

struct Counts
{
    int passed = 0;
    int failed = 0;

    void Check(bool pass, std::string const& name)
    {
        if (!pass)
            std::printf("FAIL %s\n", name.c_str());
        (pass ? passed : failed)++;
    }
};

// The plan's table, one line per row. An early end is written as the only event that ends the entry before its time
struct Expected
{
    char const* name;
    Cause cause;
    SubjectKind kind;
    bool judged;
    bool doubles;
    bool byEnd;  // the respawn's or travel's end is the entry's
    bool credit;
    bool living;
    bool gold;
    bool order;
    bool lone;  // refused, as the next four
    bool strongLone;
    bool weakParty;
    bool strongParty;
    bool handIn;
};

constexpr bool Y = true;
constexpr bool N = false;

constexpr Expected EXPECTED[] = {
    // clang-format off
    // judged, doubles, byEnd, credit, living, gold, order, lone, strong lone, weak party, strong party, hand-in
    {"dry",             Cause::Dry,          SubjectKind::Node,    N, N, Y, N, Y, N, N, Y, Y, Y, Y, N},
    {"danger judged",   Cause::Danger,       SubjectKind::Node,    Y, Y, N, Y, N, N, N, Y, N, Y, N, N},
    {"danger unjudged", Cause::Danger,       SubjectKind::Node,    N, Y, N, Y, N, N, N, Y, Y, N, N, N},
    {"not reached",     Cause::NotReached,   SubjectKind::Node,    N, Y, Y, Y, N, N, N, Y, Y, Y, Y, Y},
    {"targets dead",    Cause::TargetsDead,  SubjectKind::Quest,   N, N, Y, Y, Y, N, N, Y, Y, Y, Y, N},
    {"ender away",      Cause::EnderAway,    SubjectKind::Quest,   N, N, Y, N, N, N, N, Y, Y, Y, Y, Y},
    {"gives nothing",   Cause::GivesNothing, SubjectKind::Quest,   N, Y, N, Y, N, N, N, Y, Y, Y, Y, N},
    {"goal stalled",    Cause::GoalStalled,  SubjectKind::Goal,    N, Y, N, N, N, N, N, Y, Y, Y, Y, Y},
    {"errand failed",   Cause::ErrandFailed, SubjectKind::Errand,  N, Y, N, N, N, Y, N, Y, Y, Y, Y, Y},
    {"gather danger",   Cause::GatherDanger, SubjectKind::Zone,    N, Y, N, N, N, N, N, Y, Y, Y, Y, Y},
    {"giver skipped",   Cause::GiverSkipped, SubjectKind::Giver,   N, Y, N, N, N, N, Y, Y, Y, Y, Y, Y},
    {"giver gone",      Cause::GiverGone,    SubjectKind::Giver,   N, N, Y, N, N, N, N, Y, Y, Y, Y, Y},
    {"service order",   Cause::OrderInPlace, SubjectKind::Service, N, Y, N, N, N, N, N, Y, Y, Y, Y, Y},
    {"group stop",      Cause::OrderInPlace, SubjectKind::Stop,    N, Y, N, N, N, N, N, Y, Y, Y, Y, Y},
    {"creature there",  Cause::CreatureThere, SubjectKind::Creature, N, Y, N, N, N, N, N, Y, Y, Y, Y, N},
    // clang-format on
};

constexpr SubjectKind KINDS[] = {SubjectKind::Node,    SubjectKind::Quest, SubjectKind::Goal,
                                 SubjectKind::Errand,  SubjectKind::Zone,  SubjectKind::Giver,
                                 SubjectKind::Service, SubjectKind::Stop,  SubjectKind::Creature};

Failure FailureOf(Expected const& row, std::uint64_t id = QUEST)
{
    Failure failure;
    failure.subject = {row.kind, id};
    failure.cause = row.cause;
    failure.quests = {QUEST};
    failure.level = LEVEL;
    if (row.judged)
        failure.fight = FIGHT;
    failure.price = PRICE;
    return failure;
}

Asker Lone(std::uint8_t level = LEVEL) { return {level, Question::Work, false, {}}; }
Asker StrongLone() { return {LEVEL, Question::Work, false, {FIGHT.strength, 0, LEVEL, 1}}; }
Asker HandIn() { return {LEVEL, Question::HandIn, false, {}}; }
Asker InParty(EliteQuest::Party const& side) { return {LEVEL, Question::Work, true, side}; }

bool Refused(Book const& book, Subject const& subject, Asker const& asker, std::uint64_t nowMs)
{
    return RefusedBy(book, subject, asker, nowMs) != nullptr;
}

// The minutes the subject stays shut for the lone bot from `nowMs`; the book is asked just before and at the end
bool ShutFor(Book const& book, Subject const& subject, std::uint64_t nowMs, std::uint64_t ms)
{
    return Refused(book, subject, Lone(), nowMs) && Refused(book, subject, Lone(), nowMs + ms - 1) &&
           !Refused(book, subject, Lone(), nowMs + ms);
}

// Whether `event` ends the entry of the row at once
template <typename Event>
bool EndedBy(Expected const& row, std::uint64_t nowMs, Event const& event)
{
    Book book;
    Failure const failure = FailureOf(row);
    Add(book, failure, nowMs);
    event(book, failure.subject, nowMs + 1);
    return !Refused(book, failure.subject, Lone(), nowMs + 1);
}

void CheckRow(Counts& counts, Expected const& row, std::uint64_t start)
{
    std::string const name = std::string(row.name) + (start < WRAP ? ": " : " past 2^32: ");
    Failure const failure = FailureOf(row);
    Subject const subject = failure.subject;
    Book book;
    Added const first = Add(book, failure, start);
    counts.Check(first.written && first.repeats == 0 && !first.giveUp && !first.evicted, name + "written");
    counts.Check(ShutFor(book, subject, start, 10 * MINUTE), name + "10 minutes at first");

    counts.Check(Refused(book, subject, Lone(), start) == row.lone, name + "lone");
    counts.Check(Refused(book, subject, StrongLone(), start) == row.strongLone, name + "strong lone");
    counts.Check(Refused(book, subject, InParty(WEAK), start) == row.weakParty, name + "weak party");
    counts.Check(Refused(book, subject, InParty(STRONG), start) == row.strongParty, name + "strong party");
    counts.Check(Refused(book, subject, HandIn(), start) == row.handIn, name + "hand-in");

    for (SubjectKind const kind : KINDS)
    {
        if (kind != row.kind)
            counts.Check(!Refused(book, {kind, subject.id}, Lone(), start), name + "another kind, same number");
        bool const order = row.cause == Cause::OrderInPlace && kind == SubjectKind::Stop;
        bool const service = row.cause == Cause::OrderInPlace && kind == SubjectKind::Service;
        Book other;
        Failure wrong = failure;
        wrong.subject.kind = kind;
        counts.Check(Add(other, wrong, start).written == (kind == row.kind || order || service),
                     name + "the cause's own kinds only");
    }
    counts.Check(!Refused(book, {row.kind, subject.id + 1}, Lone(), start), name + "the neighbour stays open");
    Failure nothing = failure;
    nothing.subject.id = 0;
    counts.Check(!Add(book, nothing, start).written, name + "no subject, no entry");

    // Again while it holds (CN.58): the pause starts anew, as long as it was; a count in a row goes on
    bool const inRow = row.cause == Cause::EnderAway || row.cause == Cause::GiverGone;
    Book retold = book;
    Added const again = Add(retold, failure, start + 9 * MINUTE);
    counts.Check(again.written && again.repeats == (inRow ? 1u : 0u) && retold.entries.size() == 1 &&
                     ShutFor(retold, subject, start + 9 * MINUTE, 10 * MINUTE),
                 name + "again while it holds: a new pause");
    Add(retold, failure, again.untilMs);
    Added const third = Add(retold, failure, again.untilMs + 5 * MINUTE);
    counts.Check(
        third.giveUp == inRow && ShutFor(retold, subject, again.untilMs + 5 * MINUTE, (row.doubles ? 20 : 10) * MINUTE),
        name + "a repeat again while it holds: its own pause anew");

    // The pause of each repeat, written at the last one's end
    std::uint64_t nowMs = first.untilMs;
    std::uint32_t repeats = 0;
    for (std::uint64_t const minutes : {20, 40, 80, 80})
    {
        ++repeats;
        Added const next = Add(book, failure, nowMs);
        counts.Check(next.written && next.repeats == repeats &&
                         ShutFor(book, subject, nowMs, (row.doubles ? minutes : 10) * MINUTE),
                     name + "repeat " + std::to_string(repeats));
        counts.Check(next.giveUp == (inRow && repeats >= 2), name + "gives up at the third in a row");
        nowMs = next.untilMs;
    }

    // A failure within twice the last pause is a repeat, a later one is not; a count in a row has no such window
    for (std::uint64_t const age : {20 * MINUTE - 1, 20 * MINUTE})
    {
        Book window;
        Add(window, failure, start);
        counts.Check(Add(window, failure, start + age).repeats == (inRow || age < 20 * MINUTE ? 1u : 0u),
                     name + "the window of a repeat");
    }

    // The end somebody else knows: sooner, later than 10 minutes, already past
    for (std::uint64_t const minutes : {3, 50})
    {
        Failure known = failure;
        known.endsMs = start + minutes * MINUTE;
        Book ends;
        Add(ends, known, start);
        std::uint64_t const own = row.cause == Cause::NotReached ? minutes : std::min<std::uint64_t>(minutes, 10);
        counts.Check(ShutFor(ends, subject, start, (row.byEnd ? own : 10) * MINUTE), name + "a known end");
    }
    Failure past = failure;
    past.endsMs = start;
    Book pastEnd;
    Add(pastEnd, past, start);
    counts.Check(ShutFor(pastEnd, subject, start, 10 * MINUTE), name + "a past end is none");

    // Early ends
    counts.Check(
        EndedBy(row, start, [](Book& b, Subject const&, std::uint64_t now) { Credit(b, QUEST, now); }) == row.credit,
        name + "a credit of its quest");
    Failure foreign = failure;
    foreign.subject.id = 5;
    Book foreignCredit;
    Add(foreignCredit, foreign, start);
    Credit(foreignCredit, OTHER_QUEST, start + 1);
    counts.Check(Refused(foreignCredit, foreign.subject, Lone(), start + 1), name + "a credit of another quest");
    counts.Check(
        EndedBy(row, start, [](Book& b, Subject const& s, std::uint64_t now) { SeenAlive(b, s, now); }) == row.living,
        name + "a living target");
    counts.Check(!EndedBy(row, start,
                          [](Book& b, Subject const& s, std::uint64_t now) { SeenAlive(b, {s.kind, s.id + 1}, now); }),
                 name + "a living target elsewhere");
    counts.Check(
        EndedBy(row, start, [](Book& b, Subject const&, std::uint64_t now) { Gold(b, PRICE, now); }) == row.gold,
        name + "gold for the price");
    counts.Check(!EndedBy(row, start, [](Book& b, Subject const&, std::uint64_t now) { Gold(b, PRICE - 1, now); }),
                 name + "a copper short");
    counts.Check(
        EndedBy(row, start, [](Book& b, Subject const& s, std::uint64_t now) { OrderedTo(b, s.id, now); }) == row.order,
        name + "an order to the giver");
    counts.Check(
        !EndedBy(row, start, [](Book& b, Subject const& s, std::uint64_t now) { OrderedTo(b, s.id + 1, now); }),
        name + "an order to another giver");
    counts.Check(EndedBy(row, start, [](Book& b, Subject const&, std::uint64_t) { Level(b, LEVEL + 1); }),
                 name + "a level");
    counts.Check(!EndedBy(row, start, [](Book& b, Subject const&, std::uint64_t) { Level(b, LEVEL); }),
                 name + "the same level");
    counts.Check(
        EndedBy(row, start, [](Book& b, Subject const& s, std::uint64_t) { Success(b, s, Question::Work, FIGHT); }),
        name + "a success there");
    counts.Check(!EndedBy(row, start, [](Book& b, Subject const& s, std::uint64_t)
                          { Success(b, {s.kind, s.id + 1}, Question::Work, FIGHT); }),
                 name + "a success elsewhere");
    counts.Check(EndedBy(row, start, [](Book& b, Subject const& s, std::uint64_t)
                         { Success(b, s, Question::HandIn, FIGHT); }) == row.handIn,
                 name + "a hand-in frees only what shut hand-ins");

    counts.Check(EndedBy(row, start, [](Book& b, Subject const&, std::uint64_t) { LeftLog(b, QUEST); }) ==
                     (row.kind == SubjectKind::Quest),
                 name + "its quest left the log");
    counts.Check(!EndedBy(row, start, [](Book& b, Subject const&, std::uint64_t) { LeftLog(b, OTHER_QUEST); }),
                 name + "another quest left the log");

    // A higher level is not refused before the book hears of it, and its failure is a first one
    Book level;
    Add(level, failure, start);
    counts.Check(!Refused(level, subject, Lone(LEVEL + 1), start + 1), name + "a higher level asks");
    Failure higher = failure;
    higher.level = LEVEL + 1;
    Added const fresh = Add(level, higher, start + 1);
    counts.Check(fresh.written && fresh.repeats == 0 && level.entries.size() == 1, name + "a level forgets repeats");

    // A success forgets the repeats
    Book success;
    Add(success, failure, start);
    Success(success, subject, Question::Work, FIGHT);
    counts.Check(Add(success, failure, start + 1).repeats == 0, name + "a success forgets repeats");
}

void CheckSpecials(Counts& counts, std::uint64_t start)
{
    Expected const& danger = EXPECTED[1];
    Expected const& unjudged = EXPECTED[2];
    Expected const& unreached = EXPECTED[3];
    Subject const node{SubjectKind::Node, QUEST};
    std::string const name = start < WRAP ? "" : "past 2^32: ";

    Book book;
    Failure held = FailureOf(danger);
    held.heldUnhurt = true;
    counts.Check(!Add(book, held, start).written && book.entries.empty(),
                 name + "a fight the unhurt bot holds writes nothing");

    // The place is shut, not its quest (CN.26)
    Add(book, FailureOf(danger, 9), start);
    counts.Check(!Refused(book, {SubjectKind::Quest, QUEST}, Lone(), start), name + "danger leaves the quest open");

    // A fight won there: weaker, as strong, stronger by level only, none
    struct Won
    {
        Fight fight;
        bool frees;
        char const* name;
    };
    for (Won const& won :
         {Won{{FIGHT.strength - 1, LEVEL}, false, "a weaker fight won"}, Won{FIGHT, true, "a fight as strong won"},
          Won{{FIGHT.strength, LEVEL - 5}, false, "the same number at a lower level"},
          Won{{0, LEVEL}, false, "no fight won"}})
    {
        Book fights;
        Add(fights, FailureOf(danger), start);
        Success(fights, node, Question::Work, won.fight);
        counts.Check(Refused(fights, node, Lone(), start) == !won.frees, name + won.name);
    }

    // Judged and not judged are two entries; of judged fights the newest counts
    Book judged;
    Add(judged, FailureOf(unjudged), start);
    counts.Check(!Refused(judged, node, InParty(WEAK), start) && !Refused(judged, node, InParty({}), start),
                 name + "danger nobody judged binds no party");
    Add(judged, FailureOf(danger), start + MINUTE);
    counts.Check(judged.entries.size() == 2 && Refused(judged, node, StrongLone(), start + 10 * MINUTE - 1) &&
                     !Refused(judged, node, StrongLone(), start + 10 * MINUTE) &&
                     Refused(judged, node, Lone(), start + 11 * MINUTE - 1),
                 name + "judged later: each has its own end");
    counts.Check(
        Refused(judged, node, InParty(WEAK), start + MINUTE) && !Refused(judged, node, InParty(STRONG), start + MINUTE),
        name + "judged later: by strength");
    Failure stronger = FailureOf(danger);
    stronger.fight.strength = 4 * FIGHT.strength;
    Add(judged, stronger, start + MINUTE);
    counts.Check(Refused(judged, node, InParty(STRONG), start + MINUTE), name + "a party learns a stronger fight");
    Add(judged, FailureOf(unjudged), start + MINUTE);
    counts.Check(Refused(judged, node, InParty(STRONG), start + MINUTE), name + "an unjudged end keeps the fight");
    counts.Check(Refused(judged, node, InParty({}), start + MINUTE), name + "a party of unknown strength");
    Book strong;
    Add(strong, FailureOf(danger), start);
    counts.Check(!Refused(strong, node, StrongLone(), start), name + "a lone bot now strong enough may go back");
    Add(strong, FailureOf(unjudged), start);
    counts.Check(Refused(strong, node, StrongLone(), start) && !Refused(strong, node, InParty(STRONG), start),
                 name + "driven off again, nobody judged it: the lone bot stays away");

    // Judged or not, one count of repeats at a place (CN.25), and two entries
    for (bool const judgedFirst : {true, false})
    {
        Book turns;
        std::uint64_t nowMs = start;
        bool doubles = true;
        bool isJudged = judgedFirst;
        for (std::uint64_t const minutes : {10, 20, 40, 80, 80})
        {
            Added const turn = Add(turns, FailureOf(isJudged ? danger : unjudged), nowMs);
            doubles =
                doubles && turn.untilMs == nowMs + minutes * MINUTE && ShutFor(turns, node, nowMs, minutes * MINUTE);
            nowMs = turn.untilMs;
            isJudged = !isJudged;
        }
        counts.Check(doubles && turns.entries.size() == 2,
                     name + (judgedFirst ? "judged, unjudged" : "unjudged, judged") + " in turn: 10 to 80 minutes");
    }
    // The other of the two while one holds: as long as that one, no repeat (CN.58)
    Book during;
    Add(during, FailureOf(danger), start);
    Add(during, FailureOf(danger), start + 10 * MINUTE);
    Added const other = Add(during, FailureOf(unjudged), start + 15 * MINUTE);
    counts.Check(other.repeats == 1 && other.untilMs == start + 35 * MINUTE &&
                     !Refused(during, node, InParty(WEAK), start + 30 * MINUTE) &&
                     Refused(during, node, InParty(WEAK), start + 30 * MINUTE - 1),
                 name + "unjudged while a judged one holds: the same length, the judged end stays");
    counts.Check(Add(during, FailureOf(danger), start + 35 * MINUTE).repeats == 2, name + "then the next is a repeat");
    counts.Check(Add(during, FailureOf(unreached), start + 80 * MINUTE).repeats == 0,
                 name + "another cause there counts by itself");

    // A credit ends the hold, not the memory: the next failure is a repeat
    Book credit;
    Add(credit, FailureOf(danger), start);
    Credit(credit, QUEST, start + MINUTE);
    counts.Check(Add(credit, FailureOf(danger), start + 2 * MINUTE).repeats == 1, name + "a credit keeps the repeats");
    Credit(credit, QUEST, start + 100 * MINUTE);
    counts.Check(credit.entries.front().untilMs == start + 22 * MINUTE, name + "a credit does not lengthen an entry");
    Book quest;
    Add(quest, FailureOf(EXPECTED[6]), start);
    Credit(quest, QUEST, start + MINUTE);
    counts.Check(quest.entries.empty(), name + "a quest that gave a credit is forgotten");

    // Travel's end: a credit does not end it, a level does
    Failure travel = FailureOf(unreached);
    travel.endsMs = start + 30 * MINUTE;
    Book trips;
    Add(trips, travel, start);
    Credit(trips, QUEST, start + 1);
    counts.Check(ShutFor(trips, node, start + 1, 30 * MINUTE - 1), name + "travel's entry decides over a credit");
    counts.Check(!Refused(trips, node, Lone(LEVEL + 1), start + 1), name + "a level ends travel's too");

    // An errand that did not lack gold
    Failure errand = FailureOf(EXPECTED[8]);
    errand.price = 0;
    Book errands;
    Add(errands, errand, start);
    Gold(errands, ~0ULL, start + 1);
    counts.Check(Refused(errands, errand.subject, Lone(), start + 1), name + "gold was not the reason");

    // Two causes at one node: each has its own answer, the later end is told
    Book both;
    Add(both, FailureOf(unreached), start);
    Add(both, FailureOf(EXPECTED[0]), start + MINUTE);
    counts.Check(both.entries.size() == 2 && RefusedBy(both, node, Lone(), start + MINUTE)->cause == Cause::Dry &&
                     RefusedBy(both, node, HandIn(), start + MINUTE)->cause == Cause::NotReached,
                 name + "two causes at one node");

    // The count in a row outlives the hold; the ender that took the hand-in ends it
    Book away;
    Failure const ender = FailureOf(EXPECTED[5]);
    Add(away, ender, start);
    Add(away, ender, start + 100 * MINUTE);
    counts.Check(Add(away, ender, start + 300 * MINUTE).giveUp, name + "the third away across long gaps");
    Success(away, ender.subject, Question::HandIn);
    counts.Check(away.entries.empty(), name + "a hand-in ends the count");

    counts.Check(OrderSubject(12, 34) == Subject{SubjectKind::Service, 12} &&
                     OrderSubject(0, 34) == Subject{SubjectKind::Stop, 34},
                 name + "an order without a node: the service, else the stop");
    Book wide;
    Add(wide, FailureOf(EXPECTED[10], GIVER), start);
    counts.Check(Refused(wide, {SubjectKind::Giver, GIVER}, Lone(), start) &&
                     !Refused(wide, {SubjectKind::Giver, static_cast<std::uint32_t>(GIVER)}, Lone(), start),
                 name + "a giver's whole guid");
}

// CN24e2a: an order ends the skips of the givers it names, and only those that still hold
void CheckOrderedToGivers(Counts& counts, std::uint64_t start)
{
    Book book;
    Add(book, FailureOf(EXPECTED[10], 100), start);  // giver skipped
    Add(book, FailureOf(EXPECTED[10], 200), start);
    Add(book, FailureOf(EXPECTED[11], 300), start);  // giver gone: no order ends it
    auto const named = [](std::uint64_t giver) { return giver != 200; };
    counts.Check(OrderedToWhere(book, named, start) == 1 && !Refused(book, {SubjectKind::Giver, 100}, Lone(), start) &&
                     Refused(book, {SubjectKind::Giver, 200}, Lone(), start) &&
                     Refused(book, {SubjectKind::Giver, 300}, Lone(), start),
                 "an order to givers: the named skips end, others and a gone giver stay");
    counts.Check(OrderedToWhere(book, named, start) == 0, "an order to givers: an ended skip is not counted again");
}

void CheckEviction(Counts& counts, std::uint64_t start)
{
    auto const full = [start]
    {
        Book book;
        for (std::uint64_t id = 1; id <= MAX_ENTRIES; ++id)
            Add(book, FailureOf(EXPECTED[1], id), start + id);
        return book;
    };
    std::uint64_t const nowMs = start + 100;
    auto const has = [nowMs](Book const& book, std::uint64_t id)
    { return Refused(book, {SubjectKind::Node, id}, Lone(), nowMs); };

    Book live = full();
    counts.Check(live.entries.size() == 32 && has(live, 1), "32 entries fit");
    Added const added = Add(live, FailureOf(EXPECTED[1], 100), nowMs);
    counts.Check(added.evicted && added.evicted->subject.id == 1 && live.entries.size() == 32 && !has(live, 1) &&
                     has(live, 2) && has(live, 32) && has(live, 100),
                 "of live entries the oldest goes");

    Book over = full();
    over.entries[7].untilMs = nowMs;
    counts.Check(!Add(over, FailureOf(EXPECTED[1], 100), nowMs).evicted && has(over, 1) && !has(over, 8),
                 "an entry that is over goes before a live one");

    Book gone = full();
    gone.entries[7].untilMs = nowMs;
    gone.entries[9].untilMs = nowMs;
    gone.entries[9].pauseMs = 1;
    Add(gone, FailureOf(EXPECTED[1], 100), nowMs);
    counts.Check(Add(gone, FailureOf(EXPECTED[1], 8), nowMs).repeats == 1, "a gone entry goes before a repeat's");

    Book again = full();
    again.entries[31].untilMs = nowMs;
    Add(again, FailureOf(EXPECTED[1], 32), nowMs);
    counts.Check(again.entries.size() == 32 && has(again, 1), "a repeat pushes nothing out");

    Book renewed = full();
    Add(renewed, FailureOf(EXPECTED[1], 1), nowMs);
    Add(renewed, FailureOf(EXPECTED[1], 100), nowMs);
    counts.Check(has(renewed, 1) && !has(renewed, 2), "an entry told again is the newest");
}

struct Random
{
    std::uint32_t state;

    std::uint32_t Below(std::uint32_t bound)
    {
        state = state * 1664525 + 1013904223;
        return (state >> 8) % bound;
    }
};

// From any state of the book: offers of field work and of orders without a node, each order fails on the spot. Every
// offer is taken at most once while the clock stands. This holds for up to MAX_ENTRIES offers
void CheckNoLoop(Counts& counts, std::uint64_t start)
{
    int bad = 0;
    for (std::uint32_t seed = 1; seed <= 500; ++seed)
    {
        Random random{seed};
        Book book;
        std::uint64_t nowMs = start;
        for (std::uint32_t i = random.Below(80); i; --i)
        {
            Failure failure = FailureOf(EXPECTED[random.Below(std::size(EXPECTED))], 1 + random.Below(40));
            Add(book, failure, nowMs);
            nowMs += random.Below(5 * MINUTE);
            if (!random.Below(4))
                Credit(book, QUEST, nowMs);
        }
        bool const party = random.Below(2) != 0;
        std::vector<Failure> offers;
        for (std::uint64_t id = 1; id <= MAX_ENTRIES; ++id)
        {
            // A party's danger nobody judged is the board's (CN.40), so the party meets the causes that bind it
            std::uint32_t const pick = random.Below(4);
            Expected const& row = pick == 0   ? EXPECTED[12]
                                  : pick == 1 ? EXPECTED[13]
                                  : pick == 2 ? EXPECTED[0]
                                              : EXPECTED[party ? 3 : 2];
            offers.push_back(FailureOf(row, id));
        }
        Asker const asker = party ? InParty(WEAK) : StrongLone();
        std::uint32_t ends = 0;
        for (bool offered = true; offered && ends <= MAX_ENTRIES;)
        {
            offered = false;
            for (Failure const& offer : offers)
                if (!Refused(book, offer.subject, asker, nowMs))
                {
                    Add(book, offer, nowMs);
                    ++ends;
                    offered = true;
                    break;
                }
        }
        bad += ends > MAX_ENTRIES;
    }
    counts.Check(bad == 0, "no loop: 500 random books, every order fails on the spot");
}

// What the planner's wrapper asks (CN24b1): the credits found by reading each named quest's progress, the judged
// danger at a node, the judged dangers that ended (each told once), whether a failure renewed one that still held
void CheckReads(Counts& counts, std::uint64_t start)
{
    Failure danger;
    danger.cause = Cause::Danger;
    danger.subject = {SubjectKind::Node, 5};
    danger.level = LEVEL;
    danger.quests = {QUEST};
    danger.fight = FIGHT;
    danger.writtenMs = 7;
    Failure other = danger;
    other.subject.id = 6;
    other.quests = {OTHER_QUEST};

    Book book;
    std::optional<std::uint32_t> progress = 3;
    auto const read = [&](std::uint64_t nowMs)
    {
        ReadProgress(
            book, [&](std::uint32_t quest) { return quest == QUEST ? progress : std::optional<std::uint32_t>(1); },
            nowMs);
    };
    bool const first = !Add(book, danger, start).renewed;
    Add(book, other, start);
    read(start);
    read(start + 1);
    Entry const* const judged = JudgedAt(book, 5, LEVEL, start + 1);
    counts.Check(first && judged && judged->writtenMs == 7 && !JudgedAt(book, 5, LEVEL + 1, start + 1) &&
                     !JudgedAt(book, 9, LEVEL, start + 1) && TakeEnded(book, LEVEL, start + 1).empty(),
                 "reads: a judged danger holds while no progress is made");
    progress = std::nullopt;  // out of the log and back with less: no credit
    read(start + 2);
    progress = 2;
    read(start + 3);
    counts.Check(JudgedAt(book, 5, LEVEL, start + 3) != nullptr, "reads: a quest that left the log gives no credit");
    progress = 3;
    read(start + 4);
    std::vector<Ended> const ended = TakeEnded(book, LEVEL, start + 4);
    counts.Check(ended.size() == 1 && ended[0].entry.subject.id == 5 && std::string(ended[0].why) == "credit" &&
                     !JudgedAt(book, 5, LEVEL, start + 4) && JudgedAt(book, 6, LEVEL, start + 4) &&
                     TakeEnded(book, LEVEL, start + 4).empty(),
                 "reads: a credit ends the danger of its own quest only, told once");
    std::vector<Ended> const risen = TakeEnded(book, LEVEL + 1, start + 5);
    counts.Check(risen.size() == 1 && risen[0].entry.subject.id == 6 && std::string(risen[0].why) == "level",
                 "reads: a level-up ends a judged danger");
    Book timed;
    Add(timed, danger, start);
    bool const renewed = Add(timed, danger, start + 5 * MINUTE).renewed;
    std::uint64_t const until = timed.entries.front().untilMs;
    bool const held = TakeEnded(timed, LEVEL, until - 1).empty();
    std::vector<Ended> const late = TakeEnded(timed, LEVEL, until);
    counts.Check(renewed && held && late.size() == 1 && std::string(late[0].why) == "expired",
                 "reads: a failure during the pause renews it, its end is told as expired");
}

// What the route and the picker ask of the quests (QuestsRefused), and a quest that leaves the log (CN.61)
void CheckQuests(Counts& counts, std::uint64_t start)
{
    using Quests = std::vector<std::uint32_t>;
    Book book;
    auto const add = [&](std::uint32_t quest, Cause cause)
    {
        Failure failure;
        failure.subject = {SubjectKind::Quest, quest};
        failure.cause = cause;
        failure.level = LEVEL;
        Add(book, failure, start);
    };
    add(9, Cause::GivesNothing);
    add(3, Cause::GivesNothing);
    add(7, Cause::TargetsDead);
    add(5, Cause::EnderAway);
    add(7, Cause::EnderAway);
    Failure node;
    node.subject = {SubjectKind::Node, 3};
    node.cause = Cause::NotReached;
    node.quests = {3};
    node.level = LEVEL;
    Add(book, node, start);
    auto const read = [&](std::uint8_t level, bool ready, std::uint64_t nowMs)
    {
        return QuestsRefused(
            book, level, [ready](std::uint32_t) { return ready; }, [](std::uint32_t quest) { return quest < 20; },
            nowMs);
    };
    RefusedQuests const work = read(LEVEL, false, start);
    counts.Check(work.aside == Quests{3, 9} && work.held == Quests{5, 7},
                 "quests: those that give nothing apart from those held, each once and sorted, no node among them");
    RefusedQuests const ready = read(LEVEL, true, start);
    counts.Check(ready.aside.empty() && ready.held == Quests{5, 7},
                 "quests: a finished quest's hand-in is refused only while its ender is away (CN.63)");
    RefusedQuests const later = read(LEVEL, false, start + 10 * MINUTE);
    RefusedQuests const grown = read(LEVEL + 1, false, start);
    counts.Check(later.aside.empty() && later.held.empty() && grown.aside.empty() && grown.held.empty(),
                 "quests: a pause passed and a level free every quest");
    Subject const aside{SubjectKind::Quest, 3};
    counts.Check(LiveOf(book, aside, Cause::GivesNothing, LEVEL, start) &&
                     !LiveOf(book, aside, Cause::TargetsDead, LEVEL, start) &&
                     !LiveOf(book, aside, Cause::GivesNothing, LEVEL, start + 10 * MINUTE),
                 "quests: an entry holds for its cause and its time");
    ReadProgress(
        book, [](std::uint32_t quest) { return quest == 3 ? std::nullopt : std::optional<std::uint32_t>(0); }, start);
    counts.Check(read(LEVEL, false, start).aside == Quests{9} && read(LEVEL, false, start).held == Quests{5, 7} &&
                     RefusedBy(book, node.subject, {LEVEL, Question::Work, false, {}}, start),
                 "quests: a quest that left the log is forgotten, a node's entry about it stays");

    // A giver that is gone holds the quests its entry names; one the bot has since taken elsewhere is free
    Book gone;
    Failure giver;
    giver.subject = {SubjectKind::Giver, 77};
    giver.cause = Cause::GiverGone;
    giver.quests = {21, 5, 20};
    giver.level = LEVEL;
    giver.endsMs = start + MINUTE;
    Add(gone, giver, start);
    Failure skipped = giver;
    skipped.cause = Cause::GiverSkipped;
    skipped.quests = {22};
    Add(gone, skipped, start);
    auto const waits = [&gone](std::uint64_t nowMs)
    {
        auto const inLog = [](std::uint32_t quest) { return quest < 20; };
        return QuestsRefused(gone, LEVEL, [](std::uint32_t) { return false; }, inLog, nowMs).held;
    };
    counts.Check(waits(start) == Quests{20, 21} && waits(start + MINUTE).empty(),
                 "quests: a gone giver's takes are held until its respawn, not one in the log, nor a skipped giver's "
                 "(mutants: the log not asked; no Giver entry read)");

    // As the planner reads (SettleFailures): around each write, and not at all while the book is empty
    Book again;
    std::uint32_t progress = 3;
    auto const settle = [&]
    {
        if (!Empty(again))
            ReadProgress(again, [&progress](std::uint32_t) { return std::optional<std::uint32_t>(progress); }, start);
    };
    Failure failure;
    failure.subject = aside;
    failure.cause = Cause::GivesNothing;
    failure.level = LEVEL;
    auto const fail = [&]
    {
        settle();
        Add(again, failure, start);
        settle();
    };
    fail();
    progress = 4;
    settle();
    bool const freed = again.entries.empty();
    progress = 6;
    fail();
    counts.Check(freed && LiveOf(again, aside, Cause::GivesNothing, LEVEL, start),
                 "quests: progress made while the book was empty does not end the next failure (mutant: Empty by the "
                 "entries alone)");
}

// Awareness-7 AZ13, awareness-8 BA12 (BA.3): two deaths to one kind of creature, or three orders in a row that it
// ended, ask for its mark, whatever the quests; the mark names the nodes of those orders, and further ones join it
void CheckCreatures(Counts& counts, std::uint64_t start)
{
    constexpr std::uint32_t BOAR = 5844;
    constexpr std::uint32_t WOLF = 5846;
    using Nodes = std::vector<std::uint32_t>;
    auto const death = [](Book& in, std::uint32_t creature, std::uint32_t node = 1)
    { return CountDeath(in, creature, node).has_value(); };
    Book book;
    counts.Check(!death(book, BOAR) && !death(book, WOLF) && death(book, BOAR),
                 "creatures: the second death to the same creature, not to another");
    counts.Check(!death(book, BOAR, 4) && CountDeath(book, BOAR, 5)->nodes == Nodes{4, 5},
                 "creatures: after a mark the count starts anew, its nodes too");
    counts.Check(!death(book, 0) && !death(book, 0), "creatures: a death without a creature counts for nothing");

    // An order at `node` that the creatures shut, or none did; the creatures whose mark it writes
    using Kinds = std::vector<std::uint32_t>;
    auto const ends = [](Book& in, Kinds const& creatures, std::uint32_t node = 1)
    {
        Kinds full;
        for (ToMark const& mark : CountEnd(in, creatures, node))
            full.push_back(mark.creature);
        return full;
    };
    Kinds const none;
    Kinds const boar{BOAR};
    Kinds const wolf{WOLF};
    Book row;
    counts.Check(ends(row, boar) == none && ends(row, boar) == none && ends(row, boar) == boar,
                 "creatures: the third order in a row");
    counts.Check(ends(row, boar) == none && ends(row, boar) == none && ends(row, wolf) == none &&
                     ends(row, boar) == none && ends(row, boar) == none && ends(row, boar) == boar,
                 "creatures: an order that only another creature shut breaks the row");
    counts.Check(
        ends(row, boar) == none && ends(row, boar) == none && ends(row, none) == none && ends(row, boar) == none,
        "creatures: an order that ended otherwise breaks the row");
    Book places;
    death(places, BOAR, 7);  // keeps the count over the broken row
    ends(places, boar, 9);
    ends(places, none, 9);
    ends(places, boar, 3);
    ends(places, boar, 0);
    std::vector<ToMark> const full = CountEnd(places, boar, 2);
    counts.Check(full.size() == 1 && full[0].nodes == Nodes{3, 2},
                 "creatures: the mark names the nodes of its row alone, an order without a node none (mutant: a broken "
                 "row keeps its nodes)");
    // Quest 7702's camp (night of 2026-12-29): the order's walks are given up at the one, the other or both by turns
    Book turns;
    counts.Check(ends(turns, {WOLF, BOAR}) == none && ends(turns, {BOAR, WOLF}) == none && ends(turns, boar) == boar &&
                     ends(turns, wolf) == none && ends(turns, wolf) == none && ends(turns, wolf) == wolf,
                 "creatures: of two that shut an order's ways each keeps its own row");
    counts.Check(ends(turns, {0}) == none && turns.counts.empty(),
                 "creatures: an end without a creature counts for nothing");
    Book both;
    death(both, BOAR);
    ends(both, none);
    counts.Check(death(both, BOAR), "creatures: deaths are counted over orders that ended otherwise");

    // A count belongs to no quest, so none that leaves the log takes it along
    Book left;
    death(left, BOAR);
    counts.Check(!Empty(left), "creatures: a count alone is kept");
    LeftLog(left, QUEST);
    counts.Check(death(left, BOAR), "creatures: a quest that left the log takes no count along");
    Book many;
    for (std::uint32_t creature = 1; creature <= MAX_COUNTS + 1; ++creature)
        death(many, creature);
    counts.Check(many.counts.size() == MAX_COUNTS && !death(many, 1) && death(many, MAX_COUNTS + 1),
                 "creatures: of too many counts the oldest goes");

    Subject const subject = CreatureSubject(BOAR);
    counts.Check(CreatureOf(subject) == BOAR && !CreatureSubject(0).id,
                 "creatures: the subject is the creature, and none without one");

    auto const write = [start](Book& in, std::uint32_t creature, Nodes const& nodes)
    {
        Failure failure;
        failure.subject = CreatureSubject(creature);
        failure.cause = Cause::CreatureThere;
        failure.quests = {QUEST};
        failure.nodes = nodes;
        failure.level = LEVEL;
        return Add(in, failure, start);
    };
    auto const nothingHeld = [](std::uint32_t) { return false; };

    // While the mark holds, a node joins it and its end stays
    Book marked;
    write(marked, BOAR, {1, 2, 3});
    Entry* const mark = MarkOf(marked, BOAR, LEVEL, start + 5 * MINUTE);
    bool const joins = mark && !MarkOf(marked, WOLF, LEVEL, start) && JoinMark(*mark, 4) && !JoinMark(*mark, 4) &&
                       !JoinMark(*mark, 0) && mark->nodes == Nodes{1, 2, 3, 4};
    counts.Check(
        joins && MarkOf(marked, BOAR, LEVEL, start + 10 * MINUTE - 1) &&
            !MarkOf(marked, BOAR, LEVEL, start + 10 * MINUTE),
        "creatures: a node joins the mark once, and its end does not move (mutant: the join renews the pause)");
    for (std::uint32_t node = 5; mark && node <= MARK_NODES + 1; ++node)
        JoinMark(*mark, node);
    counts.Check(
        mark && mark->nodes.size() == MARK_NODES && mark->nodes.front() == 2 && mark->nodes.back() == MARK_NODES + 1,
        "creatures: a mark that names its most nodes gives up the oldest");

    // A credit ends the marks that close its node, and no other
    Book credit;
    write(credit, BOAR, {1, 2});
    write(credit, WOLF, {3});
    Credit(credit, QUEST, start + 1);
    CreditAt(credit, 9, nothingHeld, start + 1);
    bool const elsewhere = MarkOf(credit, BOAR, LEVEL, start + 1) && MarkOf(credit, WOLF, LEVEL, start + 1);
    CreditAt(credit, 2, nothingHeld, start + 1);
    bool const named = !MarkOf(credit, BOAR, LEVEL, start + 1) && MarkOf(credit, WOLF, LEVEL, start + 1);
    CreditAt(credit, 9, [](std::uint32_t creature) { return creature == WOLF; }, start + 1);
    counts.Check(elsewhere && named && !MarkOf(credit, WOLF, LEVEL, start + 1),
                 "creatures: a credit ends the mark that names its node or whose creature the node holds, one of the "
                 "quest from elsewhere does not");

    // The nodes that fail in a camp do not push its mark out
    Book camp;
    write(camp, BOAR, {1});
    std::uint32_t evicted = 0;
    for (std::uint32_t node = 1; node <= 2 * MAX_ENTRIES; ++node)
        if (std::optional<Entry> const out = Add(camp, FailureOf(EXPECTED[3], node), start).evicted)
            evicted += out->cause == Cause::NotReached ? 1 : 0;
    counts.Check(MarkOf(camp, BOAR, LEVEL, start) && camp.entries.size() == MAX_ENTRIES + 1 && evicted == MAX_ENTRIES,
                 "creatures: a camp's nodes fill the book beside its mark (mutant: one room for both)");
    Book marks;
    for (std::uint32_t creature = 1; creature <= MAX_ENTRIES; ++creature)
        write(marks, creature, {});
    std::optional<Entry> const out = write(marks, BOAR, {}).evicted;
    counts.Check(out && out->subject == CreatureSubject(1), "creatures: of marks alone the oldest goes");

    // Its end is told once, as a judged danger's
    Book told;
    write(told, BOAR, {1});
    bool const holds = TakeEnded(told, LEVEL, start + 1).empty();
    CreditAt(told, 1, nothingHeld, start + 2);
    std::vector<Ended> const ended = TakeEnded(told, LEVEL, start + 2);
    bool const once = TakeEnded(told, LEVEL, start + 3).empty();
    Book risen;
    write(risen, BOAR, {1});
    std::vector<Ended> const level = TakeEnded(risen, LEVEL + 1, start + 1);
    counts.Check(holds && once && ended.size() == 1 && ended[0].entry.subject == subject &&
                     std::string(ended[0].why) == "credit" && level.size() == 1 && std::string(level[0].why) == "level",
                 "creatures: the mark's end by a credit and by a level is told, once (mutant: TellsEnd without it)");
}

// Questing classic QC8 (QC.4): a quest whose targets were shut waits for company: a lone bot's work only, without an
// end of its own, until the bot is two levels higher, earns a credit of it or drops it
void CheckCompany(Counts& counts, std::uint64_t start)
{
    Failure failure;
    failure.subject = {SubjectKind::Quest, QUEST};
    failure.cause = Cause::WantsCompany;
    failure.level = LEVEL;
    Subject const subject = failure.subject;
    auto const marked = [&]()
    {
        Book book;
        Add(book, failure, start);
        return book;
    };
    Book book = marked();
    std::uint64_t const weeks = start + 30ull * 24 * 60 * MINUTE;
    counts.Check(Refused(book, subject, Lone(), start) && Refused(book, subject, StrongLone(), start) &&
                     Refused(book, subject, Lone(), weeks),
                 "company: a lone bot leaves the quest, strong or not, and no time ends it");
    counts.Check(!Refused(book, subject, InParty(WEAK), start) && !Refused(book, subject, HandIn(), start),
                 "company: a party works it, and a lone bot hands it in");
    counts.Check(Refused(book, subject, Lone(LEVEL + 1), start) && !Refused(book, subject, Lone(LEVEL + 2), start),
                 "company: it waits one level up and is open two levels up (mutant: ends at the next level)");
    Level(book, LEVEL + 1);
    bool const kept = book.entries.size() == 1;
    Level(book, LEVEL + 2);
    counts.Check(kept && book.entries.empty(), "company: the book drops it two levels up");

    Added const again = [&]()
    {
        Book twice = marked();
        return Add(twice, failure, start + MINUTE);
    }();
    counts.Check(again.written && again.renewed && !again.giveUp, "company: a second mark renews the first");
    Book credited = marked();
    Credit(credited, OTHER_QUEST, start + 1);
    bool const other = credited.entries.size() == 1;
    Credit(credited, QUEST, start + 1);
    counts.Check(other && credited.entries.empty(), "company: a credit of the quest ends it, one of another does not");
    Book dropped = marked();
    LeftLog(dropped, QUEST);
    counts.Check(dropped.entries.empty(), "company: a quest that left the log is forgotten");

    auto const ready = [](std::uint32_t quest) { return quest == OTHER_QUEST; };
    Book both = marked();
    Failure done = failure;
    done.subject.id = OTHER_QUEST;
    Add(both, done, start);
    RefusedQuests const refused = QuestsRefused(both, LEVEL, ready, [](std::uint32_t) { return true; }, start);
    counts.Check(CompanyQuests(both, LEVEL, ready, start) == std::vector<std::uint32_t>{QUEST} &&
                     CompanyQuests(both, LEVEL + 2, ready, start).empty(),
                 "company: its own list, without a quest that is ready to hand in");
    counts.Check(refused.aside.empty() && refused.held.empty(),
                 "company: it is neither set aside nor held, which would shut a party's route too");
}
}  // namespace

int main()
{
    Counts counts;
    counts.Check(std::size(CAUSES) == 15, "fifteen causes");
    // The second start lets every pause and window run across 2^32 ms, the third lies past it
    for (std::uint64_t const start : {std::uint64_t{1000}, WRAP - 5 * MINUTE, WRAP + MINUTE})
    {
        for (Expected const& row : EXPECTED)
            CheckRow(counts, row, start);
        CheckSpecials(counts, start);
        CheckOrderedToGivers(counts, start);
        CheckEviction(counts, start);
        CheckNoLoop(counts, start);
        CheckReads(counts, start);
        CheckQuests(counts, start);
        CheckCreatures(counts, start);
        CheckCompany(counts, start);
    }
    std::printf("failure book selftest: %d passed, %d failed\n", counts.passed, counts.failed);
    return counts.failed ? 1 : 0;
}
