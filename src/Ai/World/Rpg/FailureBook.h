/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_FAILUREBOOK_H
#define PLAYERBOTS_FAILUREBOOK_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "EliteQuestRules.h"
#include "WorldTravelRules.h"

// Consolidation-4 CN24 (CN.24 to CN.27, CN.40, CN.58 to CN.63): the one list of what failed for a bot and is not tried
// for a while. An entry names its subject, the cause and the quests it was about. One table (CAUSES) says who an entry
// keeps away, whether its pause doubles and what ends it early. Times are game time in ms, 64 bits. The book lives
// until logout. tests/failure-book-selftest.cpp checks every cell.
// Awareness-7 AZ13, awareness-8 BA12 (BA.3): a creature's entry, its mark, closes the field work of every quest at the
// nodes it names and at those that hold the creature. The book counts what leads to it (CreatureCount)
namespace Planner::FailureBook
{
constexpr std::size_t MAX_ENTRIES = 32;                   // and as many creatures' marks
constexpr std::uint32_t FIRST_PAUSE_MS = 10 * 60 * 1000;  // also the longest wait for a respawn
constexpr std::uint32_t GIVE_UP_IN_ROW = 3;               // the third away in a row is no_ender (QuestAway::Judge)
constexpr std::uint32_t CLOSING_DEATHS = 2;               // to one kind of creature (AZ.6)
constexpr std::uint32_t CLOSING_ENDS = 3;                 // orders in a row that one kind of creature ended (BA.3)
constexpr std::size_t MAX_COUNTS = 32;
constexpr std::uint8_t LEVELS_HELD = 1;          // a Pause::Levels entry holds at this many more (QC.4)
constexpr std::uint64_t NO_END_MS = 1ull << 48;  // its pause; PhaseOf doubles it, so not the type's maximum
constexpr std::size_t MARK_NODES = 8;            // that a mark names; one more takes the oldest's place

// The kinds do not share one number space: a goal key and a giver's guid each use all 64 bits
enum class SubjectKind : std::uint8_t
{
    Node,
    Quest,
    Goal,     // its goal key
    Errand,   // its kind, target and reason
    Zone,     // a gathering zone
    Giver,    // its guid
    Service,  // an order without a node: the creature entry of its service
    Stop,     // an order without a node and without a service's creature: the group's stop
    Creature  // its entry (CreatureSubject)
};

struct Subject
{
    SubjectKind kind{SubjectKind::Node};
    std::uint64_t id{0};

    bool operator==(Subject const& other) const = default;
};

// An order without a node is known by its service's creature, else by the group's stop
constexpr Subject OrderSubject(std::uint32_t serviceEntry, std::uint64_t groupStop)
{
    return serviceEntry ? Subject{SubjectKind::Service, serviceEntry} : Subject{SubjectKind::Stop, groupStop};
}

constexpr Subject CreatureSubject(std::uint32_t creature) { return {SubjectKind::Creature, creature}; }

constexpr std::uint32_t CreatureOf(Subject const& creatureSubject)
{
    return static_cast<std::uint32_t>(creatureSubject.id);
}

enum class Cause : std::uint8_t
{
    Dry,             // nothing left at the node
    Danger,          // with the fight awareness judged; Add writes one without a fight as DangerUnjudged
    DangerUnjudged,  // its own entry: a bot that holds an older judged fight and is driven off again must stay away
    NotReached,
    TargetsDead,
    EnderAway,
    GivesNothing,  // every node of the quest seen empty, or the stall net
    GoalStalled,   // no progress, or its start refused
    ErrandFailed,
    GatherDanger,
    GiverSkipped,
    GiverGone,      // dead or away
    OrderInPlace,   // an order without a node ended on the spot
    CreatureThere,  // the creature killed the bot or shut the ways of its orders again and again
    WantsCompany,   // an order ended because the quest's targets were shut (QC.4): a lone bot leaves it
    Count
};

enum class Answer : std::uint8_t
{
    Open,
    Shut,
    ByFight  // refuses a side too weak for the judged fight; a lone bot too (CN.60)
};

// How long an entry holds
enum class Pause : std::uint8_t
{
    Doubles,  // 10, 20, 40, 80 min
    Respawn,  // until the respawn, at most FIRST_PAUSE_MS; an unknown one holds that long
    InRow,    // as Respawn; the count in a row outlives the hold and says when to give up
    Levels    // no time ends it: until the bot is LEVELS_HELD + 1 levels higher, where any other ends at the next
};

// What ends an entry early, as bits
constexpr std::uint8_t NOTHING = 0;
constexpr std::uint8_t CREDIT = 1;  // of a quest the entry is about; a creature's mark ends by its place (CreditAt)
constexpr std::uint8_t LIVING = 2;  // a living target seen there
constexpr std::uint8_t GOLD = 4;    // the purse reaches the price the errand lacked
constexpr std::uint8_t ORDER = 8;   // an order to that giver
constexpr std::uint8_t PROGRESS = CREDIT | LIVING;

struct Row
{
    char const* word;
    std::uint32_t subjects;  // bits: Bit(SubjectKind)
    Pause pause;
    std::uint8_t endedBy;
    // Who is refused. A question that a subject never gets ("-" in the plan's table) is Shut, the safe side. A quest
    // without work now may still be handed in (CN.63)
    Answer lone;
    Answer party;
    Answer handIn;
};

using Kind = SubjectKind;

constexpr std::uint32_t Bit(SubjectKind kind) { return 1u << static_cast<std::uint32_t>(kind); }
constexpr std::uint32_t ORDER_SUBJECTS = Bit(SubjectKind::Service) | Bit(SubjectKind::Stop);

// clang-format off
inline constexpr std::array<Row, static_cast<std::size_t>(Cause::Count)> CAUSES = {{
    // word, subjects, pause, ended early by, lone bot, party, hand-in
    {"dry",             Bit(Kind::Node),   Pause::Respawn, LIVING,   Answer::Shut,    Answer::Shut,    Answer::Open},
    {"danger",          Bit(Kind::Node),   Pause::Doubles, CREDIT,   Answer::ByFight, Answer::ByFight, Answer::Open},
    {"danger_unjudged", Bit(Kind::Node),   Pause::Doubles, CREDIT,   Answer::Shut,    Answer::Open,    Answer::Open},
    {"not_reached",     Bit(Kind::Node),   Pause::Doubles, CREDIT,   Answer::Shut,    Answer::Shut,    Answer::Shut},
    {"targets_dead",    Bit(Kind::Quest),  Pause::Respawn, PROGRESS, Answer::Shut,    Answer::Shut,    Answer::Open},
    {"ender_away",      Bit(Kind::Quest),  Pause::InRow,   NOTHING,  Answer::Shut,    Answer::Shut,    Answer::Shut},
    {"gives_nothing",   Bit(Kind::Quest),  Pause::Doubles, CREDIT,   Answer::Shut,    Answer::Shut,    Answer::Open},
    {"goal_stalled",    Bit(Kind::Goal),   Pause::Doubles, NOTHING,  Answer::Shut,    Answer::Shut,    Answer::Shut},
    {"errand_failed",   Bit(Kind::Errand), Pause::Doubles, GOLD,     Answer::Shut,    Answer::Shut,    Answer::Shut},
    {"gather_danger",   Bit(Kind::Zone),   Pause::Doubles, NOTHING,  Answer::Shut,    Answer::Shut,    Answer::Shut},
    {"giver_skipped",   Bit(Kind::Giver),  Pause::Doubles, ORDER,    Answer::Shut,    Answer::Shut,    Answer::Shut},
    {"giver_gone",      Bit(Kind::Giver),  Pause::InRow,   NOTHING,  Answer::Shut,    Answer::Shut,    Answer::Shut},
    {"order_in_place",  ORDER_SUBJECTS,    Pause::Doubles, NOTHING,  Answer::Shut,    Answer::Shut,    Answer::Shut},
    {"creature_there",  Bit(Kind::Creature), Pause::Doubles, NOTHING, Answer::Shut,    Answer::Shut,    Answer::Open},
    {"wants_company",   Bit(Kind::Quest),  Pause::Levels,  CREDIT,   Answer::Shut,    Answer::Open,    Answer::Open},
}};
// clang-format on

constexpr Row const& RowOf(Cause cause) { return CAUSES[static_cast<std::size_t>(cause)]; }

// Causes with the same answer here share one count of repeats: judged or not, a fight there drove the bot off
constexpr Cause CountedAs(Cause cause) { return cause == Cause::DangerUnjudged ? Cause::Danger : cause; }

constexpr bool Ends(std::uint8_t event, Cause cause) { return (RowOf(cause).endedBy & event) != 0; }

// A fight in thousandths judged at `level` as the party's level (DangerNode); strength 0: none
struct Fight
{
    std::uint32_t strength{0};
    std::uint8_t level{0};
};

struct Failure
{
    Subject subject;
    Cause cause{Cause::Dry};
    std::vector<std::uint32_t> quests;  // what the failed work was about
    std::vector<std::uint32_t> nodes;   // CreatureThere: where the work was that led to the mark
    std::uint8_t level{0};              // the bot's
    Fight fight;                        // Danger
    bool heldUnhurt{false};             // Danger: the unhurt bot holds the judged fight; nothing is written (WS.83)
    // The end somebody else knows: the respawn, or for NotReached the end of travel's own entry for the place
    std::optional<std::uint64_t> endsMs;
    bool given{false};           // endsMs holds for any cause, and a failure after it is no repeat (planner-8 PQ14b)
    std::uint64_t price{0};      // ErrandFailed: the price the purse did not reach; 0: gold was not the reason
    std::uint32_t writtenMs{0};  // getMSTime() now, to compare with a held plan's snapshot
};

struct Entry
{
    Subject subject;
    Cause cause{Cause::Dry};
    std::vector<std::uint32_t> quests;
    std::vector<std::uint32_t> nodes;  // CreatureThere: the nodes the mark names, oldest first (JoinMark)
    std::uint8_t level{0};
    Fight fight;
    std::uint64_t price{0};
    std::uint64_t sinceMs{0};
    std::uint64_t untilMs{0};   // refuses while now is before this
    std::uint64_t pauseMs{0};   // as written: an early end does not shorten the memory of the repeats
    std::uint32_t repeats{0};   // failures in a row before this one
    bool travelDecides{false};  // the end is travel's: a credit does not end it, travel would still refuse the walk
    std::uint32_t writtenMs{0};
    bool given{false};  // Failure::given
    bool told{false};   // its end was given out (TakeEnded)
};

// What one kind of creature did to the bot's orders since its last mark, whatever their quests, and at which nodes
struct CreatureCount
{
    std::uint32_t creature{0};
    std::uint32_t deaths{0};
    std::uint32_t endsInRow{0};
    std::vector<std::uint32_t> deathNodes{};
    std::vector<std::uint32_t> endNodes{};
};

struct Book
{
    std::vector<Entry> entries;         // oldest first
    std::vector<CreatureCount> counts;  // oldest first
    // The progress last read of each quest an entry names (ReadProgress)
    std::vector<std::pair<std::uint32_t, std::uint32_t>> progress;
};

enum class Phase : std::uint8_t
{
    Live,
    Repeat,  // over, but the next failure of it is a repeat
    Gone
};

inline Phase PhaseOf(Entry const& entry, std::uint8_t level, std::uint64_t nowMs)
{
    if (level > entry.level)
        return Phase::Gone;
    if (nowMs < entry.untilMs)
        return Phase::Live;
    if (entry.given)
        return Phase::Gone;
    if (RowOf(entry.cause).pause == Pause::InRow || nowMs < entry.sinceMs + 2 * entry.pauseMs)
        return Phase::Repeat;
    return Phase::Gone;
}

struct Added
{
    bool written{false};  // false: nothing to write
    bool renewed{false};  // an entry of the same count still held
    std::uint64_t untilMs{0};
    std::uint32_t repeats{0};
    bool giveUp{false};            // the third in a row of a cause that counts them
    std::optional<Entry> evicted;  // a live entry pushed out
};

namespace Detail
{
inline std::uint64_t EndOf(Failure const& failure, std::uint32_t repeats, std::uint64_t nowMs)
{
    if (RowOf(failure.cause).pause == Pause::Levels)
        return nowMs + NO_END_MS;
    bool const known = failure.endsMs && *failure.endsMs > nowMs;  // a past end says nothing of this failure
    if (RowOf(failure.cause).pause != Pause::Doubles)
        return known ? std::min(*failure.endsMs, nowMs + FIRST_PAUSE_MS) : nowMs + FIRST_PAUSE_MS;
    if (known && (failure.cause == Cause::NotReached || failure.given))
        return *failure.endsMs;
    return nowMs + WorldTravel::StuckAvoidMs(FIRST_PAUSE_MS, repeats);
}

// The creatures' marks have room of their own: a camp's failed nodes do not push out the mark that closes the camp
constexpr bool SameRoom(Cause one, Cause other)
{
    return (one == Cause::CreatureThere) == (other == Cause::CreatureThere);
}

// One entry less in the full room of `cause`: a gone one, else one that is over, else the oldest
inline std::optional<Entry> Evict(Book& book, Cause cause, std::uint8_t level, std::uint64_t nowMs)
{
    for (Phase const phase : {Phase::Gone, Phase::Repeat})
    {
        auto const found =
            std::find_if(book.entries.begin(), book.entries.end(), [&](Entry const& entry)
                         { return SameRoom(entry.cause, cause) && PhaseOf(entry, level, nowMs) == phase; });
        if (found == book.entries.end())
            continue;
        book.entries.erase(found);
        return std::nullopt;
    }
    auto const oldest = std::find_if(book.entries.begin(), book.entries.end(),
                                     [cause](Entry const& entry) { return SameRoom(entry.cause, cause); });
    Entry const evicted = *oldest;
    book.entries.erase(oldest);
    return evicted;
}

inline bool Names(Entry const& entry, std::uint32_t quest)
{
    return std::find(entry.quests.begin(), entry.quests.end(), quest) != entry.quests.end();
}

inline void End(Entry& entry, std::uint64_t nowMs) { entry.untilMs = std::min(entry.untilMs, nowMs); }

inline bool AsStrong(Fight won, Fight held)
{
    return won.strength && EliteQuest::StrengthAt(won.strength, won.level, held.level) >= held.strength;
}
}  // namespace Detail

// Writes a failure; the newest replaces the entry of the same subject and cause. Its pause doubles with each repeat
// (CN.25), judged and unjudged danger counted together. While an entry of that count still holds (a party was driven
// off again), the pause starts anew and does not double (CN.58); only a count in a row goes on. Nothing is written for
// a subject the cause does not know
inline Added Add(Book& book, Failure failure, std::uint64_t nowMs)
{
    Added added;
    if (failure.cause == Cause::Danger && !failure.fight.strength)
        failure.cause = Cause::DangerUnjudged;
    Row const& row = RowOf(failure.cause);
    if (!failure.subject.id || !(row.subjects & Bit(failure.subject.kind)) ||
        (failure.cause == Cause::Danger && failure.heldUnhurt))
        return added;
    bool known = false;
    bool holds = false;
    for (Entry const& entry : book.entries)
    {
        if (entry.subject != failure.subject || CountedAs(entry.cause) != CountedAs(failure.cause))
            continue;
        Phase const phase = PhaseOf(entry, failure.level, nowMs);
        if (phase == Phase::Gone)
            continue;
        known = true;
        holds = holds || phase == Phase::Live;
        added.repeats = std::max(added.repeats, entry.repeats);
    }
    added.renewed = holds;
    if (known && (!holds || row.pause == Pause::InRow))
        ++added.repeats;
    std::erase_if(book.entries, [&failure](Entry const& entry)
                  { return entry.subject == failure.subject && entry.cause == failure.cause; });
    if (static_cast<std::size_t>(std::count_if(book.entries.begin(), book.entries.end(), [&failure](Entry const& entry)
                                               { return Detail::SameRoom(entry.cause, failure.cause); })) >=
        MAX_ENTRIES)
        added.evicted = Detail::Evict(book, failure.cause, failure.level, nowMs);

    Entry entry;
    entry.subject = failure.subject;
    entry.cause = failure.cause;
    entry.quests = failure.quests;
    entry.nodes = failure.nodes;
    entry.level = static_cast<std::uint8_t>(failure.level + (row.pause == Pause::Levels ? LEVELS_HELD : 0));
    entry.fight = failure.fight;
    entry.price = failure.price;
    entry.writtenMs = failure.writtenMs;
    entry.sinceMs = nowMs;
    entry.untilMs = Detail::EndOf(failure, added.repeats, nowMs);
    entry.pauseMs = entry.untilMs - nowMs;
    entry.repeats = added.repeats;
    entry.given = failure.given;
    entry.travelDecides = failure.cause == Cause::NotReached && failure.endsMs && *failure.endsMs > nowMs;
    book.entries.push_back(entry);

    added.written = true;
    added.untilMs = entry.untilMs;
    added.giveUp = row.pause == Pause::InRow && added.repeats + 1 >= GIVE_UP_IN_ROW;
    return added;
}

enum class Question : std::uint8_t
{
    Work,   // field work at a node or for a quest; the start of a goal, an errand, an order without a node
    HandIn  // a hand-in or an accept
};

struct Asker
{
    std::uint8_t level{0};
    Question question{Question::Work};
    bool inParty{false};
    // The party's strength, a lone bot's own unhurt one (EliteQuest::FightStrength); size 0 holds no judged fight
    EliteQuest::Party side;
};

inline bool Refuses(Entry const& entry, Asker const& asker, std::uint64_t nowMs)
{
    if (PhaseOf(entry, asker.level, nowMs) != Phase::Live)
        return false;
    Row const& row = RowOf(entry.cause);
    Answer const answer = asker.question == Question::HandIn ? row.handIn : asker.inParty ? row.party : row.lone;
    if (answer == Answer::ByFight)
        return !EliteQuest::HoldsStrength(asker.side, entry.fight.strength, entry.fight.level);
    return answer == Answer::Shut;
}

// The entry that keeps the asker from the subject, of several the last to end; none: it may go. The pointer holds
// until the book changes
inline Entry const* RefusedBy(Book const& book, Subject const& subject, Asker const& asker, std::uint64_t nowMs)
{
    Entry const* refusing = nullptr;
    for (Entry const& entry : book.entries)
        if (entry.subject == subject && Refuses(entry, asker, nowMs) &&
            (!refusing || entry.untilMs > refusing->untilMs))
            refusing = &entry;
    return refusing;
}

// A credit of `quest`, wherever it came: it ends what was about that quest. For a node the repeats stay in memory (the
// node itself gave nothing); for the quest it is a success
inline void Credit(Book& book, std::uint32_t quest, std::uint64_t nowMs)
{
    std::erase_if(book.entries, [quest](Entry const& entry)
                  { return Ends(CREDIT, entry.cause) && entry.subject == Subject{SubjectKind::Quest, quest}; });
    for (Entry& entry : book.entries)
        if (Ends(CREDIT, entry.cause) && !entry.travelDecides && Detail::Names(entry, quest))
            Detail::End(entry, nowMs);
}

// A success at the subject, progress of a goal included: its entries go, repeats too. A hand-in proves nothing about
// the field work there, and a judged danger goes only by a fight as strong (`won`)
inline void Success(Book& book, Subject const& subject, Question question = Question::Work, Fight won = {})
{
    std::erase_if(book.entries,
                  [&](Entry const& entry)
                  {
                      if (entry.subject != subject)
                          return false;
                      if (question == Question::HandIn)
                          return RowOf(entry.cause).handIn == Answer::Shut;
                      return !entry.fight.strength || Detail::AsStrong(won, entry.fight);
                  });
}

namespace Detail
{
inline CreatureCount& CountOf(Book& book, std::uint32_t creature)
{
    auto const found = std::find_if(book.counts.begin(), book.counts.end(),
                                    [creature](CreatureCount const& count) { return count.creature == creature; });
    if (found != book.counts.end())
        return *found;
    if (book.counts.size() >= MAX_COUNTS)
        book.counts.erase(book.counts.begin());
    return book.counts.emplace_back(CreatureCount{creature});
}

// True: the node is new in the list; an order without a node (0) adds none
inline bool AddNode(std::vector<std::uint32_t>& nodes, std::uint32_t node)
{
    if (!node || std::find(nodes.begin(), nodes.end(), node) != nodes.end())
        return false;
    nodes.push_back(node);
    return true;
}
}  // namespace Detail

// The creature's mark that holds now; none: null. The pointer holds until the book changes
inline Entry* MarkOf(Book& book, std::uint32_t creature, std::uint8_t level, std::uint64_t nowMs)
{
    for (Entry& entry : book.entries)
        if (entry.cause == Cause::CreatureThere && entry.subject == CreatureSubject(creature) &&
            PhaseOf(entry, level, nowMs) == Phase::Live)
            return &entry;
    return nullptr;
}

// While the mark holds, the creature shut one more order: its node is closed at once, and the mark's end stays where it
// is (BA.3). True: the mark did not name the node yet
inline bool JoinMark(Entry& mark, std::uint32_t node)
{
    if (!Detail::AddNode(mark.nodes, node))
        return false;
    if (mark.nodes.size() > MARK_NODES)
        mark.nodes.erase(mark.nodes.begin());
    return true;
}

// A creature whose mark to write, and the nodes that led to it
struct ToMark
{
    std::uint32_t creature{0};
    std::vector<std::uint32_t> nodes;
};

// The creature killed the bot while an order ran whose field work was at `node`. Returns the mark to write; the count
// then starts anew, because the entry's repeats remember what was before
inline std::optional<ToMark> CountDeath(Book& book, std::uint32_t creature, std::uint32_t node)
{
    if (!creature)
        return std::nullopt;
    CreatureCount& count = Detail::CountOf(book, creature);
    Detail::AddNode(count.deathNodes, node);
    if (++count.deaths < CLOSING_DEATHS)
        return std::nullopt;
    ToMark const mark{creature, count.deathNodes};
    count = {creature};
    return mark;
}

// An order whose field work was at `node` ended: because `creatures`, each once, shut its ways, or otherwise (none).
// Each order counts once, whatever its quests. A row goes on only for those creatures: two that take turns in one camp
// both keep theirs. Returns the marks to write, as CountDeath
inline std::vector<ToMark> CountEnd(Book& book, std::span<std::uint32_t const> creatures, std::uint32_t node)
{
    std::vector<ToMark> full;
    for (CreatureCount& count : book.counts)
        if (std::find(creatures.begin(), creatures.end(), count.creature) == creatures.end())
        {
            count.endsInRow = 0;
            count.endNodes.clear();
        }
    std::erase_if(book.counts, [](CreatureCount const& count) { return !count.deaths && !count.endsInRow; });
    for (std::uint32_t const creature : creatures)
    {
        if (!creature)
            continue;
        CreatureCount& count = Detail::CountOf(book, creature);
        Detail::AddNode(count.endNodes, node);
        if (++count.endsInRow < CLOSING_ENDS)
            continue;
        full.push_back({creature, count.endNodes});
        count = {creature};
    }
    return full;
}

// A credit came from `node`: the marks that close it end, those that name it and those whose creature it holds
// (`holds(creature)`). A credit elsewhere says nothing about a camp
template <typename Holds>
void CreditAt(Book& book, std::uint32_t node, Holds const& holds, std::uint64_t nowMs)
{
    for (Entry& entry : book.entries)
        if (entry.cause == Cause::CreatureThere && nowMs < entry.untilMs &&
            (std::find(entry.nodes.begin(), entry.nodes.end(), node) != entry.nodes.end() ||
             holds(CreatureOf(entry.subject))))
            Detail::End(entry, nowMs);
}

// The quest left the log: what failed for it is forgotten (CN.61); a node's or a creature's entry about it stays
inline void LeftLog(Book& book, std::uint32_t quest)
{
    std::erase_if(book.entries,
                  [quest](Entry const& entry) { return entry.subject == Subject{SubjectKind::Quest, quest}; });
}

// A living target seen at the node, or one of the quest
inline void SeenAlive(Book& book, Subject const& subject, std::uint64_t nowMs)
{
    for (Entry& entry : book.entries)
        if (entry.subject == subject && Ends(LIVING, entry.cause))
            Detail::End(entry, nowMs);
}

// The purse holds `gold`
inline void Gold(Book& book, std::uint64_t gold, std::uint64_t nowMs)
{
    for (Entry& entry : book.entries)
        if (Ends(GOLD, entry.cause) && entry.price && gold >= entry.price)
            Detail::End(entry, nowMs);
}

// An order sends the bot to the givers `match(guid)` names. Returns how many entries that still held it ended
template <typename Match>
std::size_t OrderedToWhere(Book& book, Match const& match, std::uint64_t nowMs)
{
    std::size_t ended = 0;
    for (Entry& entry : book.entries)
        if (entry.subject.kind == SubjectKind::Giver && Ends(ORDER, entry.cause) && nowMs < entry.untilMs &&
            match(entry.subject.id))
        {
            Detail::End(entry, nowMs);
            ++ended;
        }
    return ended;
}

inline void OrderedTo(Book& book, std::uint64_t giver, std::uint64_t nowMs)
{
    OrderedToWhere(book, [giver](std::uint64_t id) { return id == giver; }, nowMs);
}

// Finds the credits: each quest an entry names whose progress rose since the last read gets one. `progressOf(quest)`:
// nothing for a quest that is not in the log: its own entries go (LeftLog). Call it before a failure is written and
// after, so the new entry's quests start from their progress of now
template <typename ProgressOf>
void ReadProgress(Book& book, ProgressOf const& progressOf, std::uint64_t nowMs)
{
    std::vector<std::pair<std::uint32_t, std::uint32_t>> const before = std::exchange(book.progress, {});
    auto const at = [](auto& list, std::uint32_t quest)
    { return std::find_if(list.begin(), list.end(), [quest](auto const& one) { return one.first == quest; }); };
    std::vector<std::uint32_t> risen;
    std::vector<std::uint32_t> left;
    auto const read = [&](std::uint32_t quest)
    {
        if (at(book.progress, quest) != book.progress.end())
            return;
        std::optional<std::uint32_t> const now = progressOf(quest);
        if (!now)
        {
            left.push_back(quest);
            return;
        }
        book.progress.push_back({quest, *now});
        if (auto const last = at(before, quest); last != before.end() && *now > last->second)
            risen.push_back(quest);
    };
    for (Entry const& entry : book.entries)
    {
        for (std::uint32_t const quest : entry.quests)
            read(quest);
        if (entry.subject.kind == SubjectKind::Quest)
            read(static_cast<std::uint32_t>(entry.subject.id));
    }
    for (std::uint32_t const quest : risen)
        Credit(book, quest, nowMs);
    for (std::uint32_t const quest : left)
        LeftLog(book, quest);
}

// Nothing to keep or read: no entry, no count, and no progress left from one that is gone. Such a rest would count what
// the quest gained since then as a credit of its next failure
inline bool Empty(Book const& book) { return book.entries.empty() && book.counts.empty() && book.progress.empty(); }

// The entry of the subject and the cause that holds now, whoever asks; none: null. The pointer holds until the book
// changes
inline Entry const* LiveOf(Book const& book, Subject const& subject, Cause cause, std::uint8_t level,
                           std::uint64_t nowMs)
{
    for (Entry const& entry : book.entries)
        if (entry.cause == cause && entry.subject == subject && PhaseOf(entry, level, nowMs) == Phase::Live)
            return &entry;
    return nullptr;
}

// The judged danger that holds at the node now
inline Entry const* JudgedAt(Book const& book, std::uint32_t node, std::uint8_t level, std::uint64_t nowMs)
{
    return LiveOf(book, {SubjectKind::Node, node}, Cause::Danger, level, nowMs);
}

// The quests the book keeps the bot from now, each list sorted
struct RefusedQuests
{
    std::vector<std::uint32_t> aside;  // they give nothing: the route's alone
    std::vector<std::uint32_t> held;   // the ender or the giver is away or the targets are dead: the picker's too
};

// `ready(quest)`: only the hand-in is left, which a quest without work now leaves open (CN.63). `inLog(quest)`: the bot
// has it, so a giver that is gone holds it no more
template <typename Ready, typename InLog>
RefusedQuests QuestsRefused(Book const& book, std::uint8_t level, Ready const& ready, InLog const& inLog,
                            std::uint64_t nowMs)
{
    RefusedQuests refused;
    for (Entry const& entry : book.entries)
    {
        if (entry.cause == Cause::GiverGone && Refuses(entry, {level, Question::Work, false, {}}, nowMs))
            std::copy_if(entry.quests.begin(), entry.quests.end(), std::back_inserter(refused.held),
                         [&inLog](std::uint32_t quest) { return !inLog(quest); });
        // One that wants company is shut for a lone bot only (CompanyQuests)
        if (entry.subject.kind != SubjectKind::Quest || entry.cause == Cause::WantsCompany)
            continue;
        std::uint32_t const quest = static_cast<std::uint32_t>(entry.subject.id);
        if (Refuses(entry, {level, ready(quest) ? Question::HandIn : Question::Work, false, {}}, nowMs))
            (entry.cause == Cause::GivesNothing ? refused.aside : refused.held).push_back(quest);
    }
    for (std::vector<std::uint32_t>* quests : {&refused.aside, &refused.held})
    {
        std::sort(quests->begin(), quests->end());
        quests->erase(std::unique(quests->begin(), quests->end()), quests->end());
    }
    return refused;
}

// Questing classic QC8 (QC.4): the quests whose work waits until the bot has a group, sorted. They are open to a group,
// so they are not among QuestsRefused. `ready(quest)`: no work of it is left
template <typename Ready>
std::vector<std::uint32_t> CompanyQuests(Book const& book, std::uint8_t level, Ready const& ready, std::uint64_t nowMs)
{
    std::vector<std::uint32_t> quests;
    for (Entry const& entry : book.entries)
        if (std::uint32_t const quest = static_cast<std::uint32_t>(entry.subject.id);
            entry.cause == Cause::WantsCompany &&
            Refuses(entry, {level, ready(quest) ? Question::HandIn : Question::Work, false, {}}, nowMs))
            quests.push_back(quest);
    std::sort(quests.begin(), quests.end());
    return quests;
}

// The zones whose gathering the book refuses, sorted
inline std::vector<std::uint32_t> ZonesRefused(Book const& book, std::uint8_t level, std::uint64_t nowMs)
{
    std::vector<std::uint32_t> zones;
    for (Entry const& entry : book.entries)
        if (entry.subject.kind == SubjectKind::Zone && Refuses(entry, {level, Question::Work, false, {}}, nowMs))
            zones.push_back(static_cast<std::uint32_t>(entry.subject.id));
    std::sort(zones.begin(), zones.end());
    return zones;
}

struct Ended
{
    Entry entry;
    char const* why;  // level, credit, expired; the owner's: evicted, held
};

// The causes whose entries get a row when they end: a judged danger, a creature's mark
constexpr bool TellsEnd(Cause cause) { return cause == Cause::Danger || cause == Cause::CreatureThere; }

// The entries with such a row that ended since the last call, each once
inline std::vector<Ended> TakeEnded(Book& book, std::uint8_t level, std::uint64_t nowMs)
{
    std::vector<Ended> ended;
    for (Entry& entry : book.entries)
    {
        if (!TellsEnd(entry.cause) || entry.told || PhaseOf(entry, level, nowMs) == Phase::Live)
            continue;
        entry.told = true;
        bool const early = entry.untilMs < entry.sinceMs + entry.pauseMs;
        ended.push_back({entry, level > entry.level ? "level" : early ? "credit" : "expired"});
    }
    return ended;
}

// The bot is at `level`: a higher level than an entry's ends it (CN.24), repeats too
inline void Level(Book& book, std::uint8_t level)
{
    std::erase_if(book.entries, [level](Entry const& entry) { return level > entry.level; });
}
}  // namespace Planner::FailureBook

#endif
