/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Consolidation-4 CN24a2: the old failure lists (copies of what CN24b1, CN24b2 and CN24c took out of GoalInterface.h:
// OldBlocks, OldNodes, OldQuests, OldErrands) and the book (FailureBook.h) get the same random
// events and the same questions after each one.
//
// The invariant (PLAN 3.2). From any state of the book, a bot whose every order ends at once on the spot runs out of
// offers after at most as many ends as it has offers, orders without a node included. It covers up to MAX_ENTRIES
// offers whose failure the book writes and which that entry refuses. Outside it, by the cause table: a hand-in or an
// accept that ends in danger or gives nothing, a danger the unhurt bot holds (nothing is written, so an entry's judged
// fight is always one its bot does not hold), a party at a danger nobody judged.
//
// The differences. A third side, the Reference, states every rule in its old and its new form, one switch per rule.
// With all switches old it must answer as the old lists, with all new as the book. So a difference that no switch
// names fails one of the two equalities. The switches turn on in the order of the enum; a difference belongs to each
// rule whose switch changes the answer.
//
//   class            old                                              new
//   D1 log           any log change frees nodes and goals             only a credit of a quest the entry is about
//   D2 empty camp    10 min                                           the respawn (at most 10 min) or a living target
//   D3 level         frees danger, set-asides and the missed errand   frees every entry
//   D4 doubling      10 min each time                                 10, 20, 40, 80 min; one count for
//                                                                     danger, judged or not
//   D5 errand pause  5 min for the whole kind, then 5, 10, 20, 40     10 min and doubled, this errand only
//   D6 endless hold  second miss until gold or level; a quest that    time ends all, gold ends an errand early
//                    gives nothing until level or credit
//   D7 success       repeats never forgotten                          forgotten; also after twice the last pause
//   D8 quest stays   the same danger twice sets the quests aside      the node only
//   D9 field only    unjudged danger shuts the whole node             the lone bot's field work (CN.40: no party)
//   D10 reset        empty after a map change                         kept
//   D11 errands      a second errand overwrites the first             both held
//   D12 size         8 and 8, oldest pushed out                       32, shared
//
// No difference: a fishing trip with a catch pauses its water 10 min each time (PX.11), a success before each entry.
//
// Two differences the user decided, each with its switch:
//   CN.59 two causes  one cause per node or quest, the newest; an     each has its own entry
//                     unjudged danger is not written beside a judged
//   CN.63 hand-in     a quest set aside or held is shut whole         its hand-in stays open
//
// As the old lists by the user's answers, so without a switch: a failure told again while it holds starts a new pause
// (CN.58), a lone bot that holds the judged fight may go (CN.60), a quest that left the log is forgotten (CN.61), a
// credit of the quest ends a hold for dead targets (CN.62).
//
// Not compared: the route's key (EndInPlace counts what the book does not hold: goal-apply-selftest), a start refused
// where the bot stands (neither side writes), a held plan's older snapshot (HeldPlanMemory), travel's own end, skipped
// givers and the gathering zone. Nor the old turn of dead targets into a quest that gives nothing, once twice their
// respawn passed: the caller tells the book which of the two it is.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "FailureBook.h"
#include "GoalInterface.h"
#include "NodeOffers.h"

namespace
{
namespace FB = Planner::FailureBook;
namespace GA = Planner::GoalApply;
namespace QA = Planner::QuestAside;
namespace Goals = Planner::Goals;
namespace EliteQuest = Planner::EliteQuest;

using FB::Cause;
using FB::Fight;
using FB::Subject;
using FB::SubjectKind;

constexpr std::uint64_t SECOND = 1000;
constexpr std::uint64_t MINUTE = 60 * SECOND;
constexpr std::uint32_t BLOCK = 10 * MINUTE;
constexpr std::uint64_t NEVER = ~0ULL;
constexpr std::uint64_t LONGEST_PAUSE = 80 * MINUTE;
constexpr std::uint8_t FIRST_LEVEL = 30;
constexpr std::uint32_t FIELD_QUESTS = 3;  // quests 1 to 3 have field work
constexpr std::uint32_t QUESTS = 5;        // 4 and 5 are done: only their ender is asked
constexpr std::uint32_t GOALS = 4;
constexpr std::uint32_t CAMP_NODE = 1000;  // plus the quest: the one listed node of its rounds
constexpr int LOOP_OFFERS = static_cast<int>(FB::MAX_ENTRIES);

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

struct Random
{
    std::uint32_t state;

    std::uint32_t Below(std::uint32_t bound)
    {
        state = state * 1664525 + 1013904223;
        return (state >> 8) % bound;
    }

    bool OneIn(std::uint32_t bound) { return Below(bound) == 0; }
};

struct ErrandSpec
{
    Goals::GoalKind kind;
    std::uint32_t target;
    char const* reason;
    std::uint64_t price;
};

// Two of one kind, a bag trip, and one that costs nothing
constexpr std::array<ErrandSpec, 4> ERRANDS{{{Goals::GoalKind::Errand, 71, "repair", 500},
                                             {Goals::GoalKind::Errand, 72, "stock", 900},
                                             {Goals::GoalKind::BuyBag, 73, "bag", 700},
                                             {Goals::GoalKind::Errand, 71, "stock", 0}}};

// What both sides are told: the bot as it stands
struct Now
{
    std::uint64_t ms{0};
    std::uint8_t level{FIRST_LEVEL};
    std::uint64_t log{1};
    std::uint64_t gold{0};
    std::array<std::uint32_t, QUESTS + 1> progress{};
    std::uint32_t goneQuest{0};  // out of the log while the sides are asked

    std::uint32_t Ms32() const { return static_cast<std::uint32_t>(ms); }
};

enum class EventKind : std::uint8_t
{
    Order,  // an order at a node ended by `cause`
    GoalFailed,
    GoalRefused,
    GoalProgress,
    GoalCaught,    // a fishing trip with a catch
    GivesNothing,  // every listed node seen empty and no respawn known, or the stall net twice
    TargetsDead,
    EnderAway,
    HandedIn,
    ErrandFailed,
    ErrandRefused,
    ErrandDone,
    Credit,
    Loot,  // the log changes, no quest does
    SeenAlive,
    Level,
    Gold,
    QuestLeft,
    Reset,
    Clock
};

struct Event
{
    EventKind kind{EventKind::Clock};
    std::uint32_t node{0};
    std::uint32_t quest{0};
    std::uint32_t index{0};  // the goal or the errand
    Cause cause{Cause::Dry};
    std::vector<std::uint32_t> quests;
    Fight fight;             // judged at the order; a credit's: the fight won
    bool heldUnhurt{false};  // judged, and the unhurt bot holds it
    bool refusedHere{false};
    bool viaStalls{false};
    bool logChanges{false};
    bool tripDeaths{false};
    bool secondSpot{false};
    std::optional<std::uint64_t> backMs;  // until the respawn
    bool sameDanger{false};               // the old side's word for a danger end (SpotEndOf), its input to D8
};

enum class Side : std::uint8_t
{
    Lone,
    Party,
    HandIn
};

struct Question
{
    Subject subject;  // an errand's id: its index plus 1
    Side side{Side::Lone};
};

struct Strengths
{
    EliteQuest::Party lone;
    EliteQuest::Party party;
};

std::uint64_t KeyOf(std::uint32_t goal) { return (static_cast<std::uint64_t>(GA::Executor::Grind) << 56) | goal; }

// ---- The old lists ----

// The blocked goals as GoalInterface.h had them until CN24c, all for one log signature
struct OldBlocks
{
    static constexpr std::uint64_t ORDER_KEY = 1ULL << 63;
    static constexpr std::size_t MAX_STALLED = 8;

    struct Block
    {
        std::uint64_t key{0};
        std::uint32_t sinceMs{0};
    };
    std::uint64_t log{0};
    std::vector<Block> blocks;

    static bool Holds(Block const& block, std::uint32_t nowMs)
    {
        return static_cast<std::int32_t>(nowMs - block.sinceMs) < static_cast<std::int32_t>(BLOCK);
    }

    bool MayStart(std::uint64_t key, std::uint64_t atLog, std::uint32_t nowMs) const
    {
        return log != atLog || std::none_of(blocks.begin(), blocks.end(), [&](Block const& block)
                                            { return block.key == key && Holds(block, nowMs); });
    }

    void Write(std::uint64_t key, std::uint64_t atLog, std::uint32_t nowMs)
    {
        if (log != atLog)
            blocks.clear();
        log = atLog;
        std::erase_if(blocks, [&](Block const& block) { return block.key == key || !Holds(block, nowMs); });
        if (blocks.size() >= MAX_STALLED)
            blocks.erase(blocks.begin());
        blocks.push_back({key, nowMs});
    }

    // A changed log lifts every goal's block; an order's written at this very log stays
    void Lift(std::uint64_t atLog)
    {
        if (log == atLog)
            std::erase_if(blocks, [](Block const& block) { return !(block.key & ORDER_KEY); });
        else
            blocks.clear();
    }
};

// The waits of failed and missed errands as GoalInterface.h had them until CN24c
struct OldErrands
{
    static constexpr std::uint32_t WAIT_MS = 5 * MINUTE;

    std::array<std::uint32_t, static_cast<std::size_t>(Goals::GoalKind::Count)> failedMs{};
    std::optional<std::uint32_t> missed;  // the errand
    std::uint8_t level{0};
    std::uint32_t lastMs{0};
    std::uint32_t repeats{0};

    bool SameMissed(std::uint32_t errand, std::uint8_t nowLevel) const { return missed == errand && level == nowLevel; }

    void Miss(std::uint32_t errand, Now const& now)
    {
        repeats = SameMissed(errand, now.level) ? std::min(repeats + 1, WorldTravel::STUCK_REPEAT_MAX) : 0;
        missed = errand;
        level = now.level;
        lastMs = now.Ms32();
    }

    // A trip ended by its deaths stamps no kind, but a bag trip's does
    void Fail(std::uint32_t errand, bool tripDeaths, Now const& now)
    {
        Goals::GoalKind const kind = ERRANDS[errand].kind;
        if (kind != Goals::GoalKind::Errand || !tripDeaths)
            failedMs[static_cast<std::size_t>(kind)] = std::max<std::uint32_t>(now.Ms32(), 1);
        Miss(errand, now);
    }

    void Done(std::uint32_t errand, Now const& now)
    {
        failedMs[static_cast<std::size_t>(ERRANDS[errand].kind)] = 0;
        if (SameMissed(errand, now.level))
            missed.reset();
    }

    bool Waits(std::uint32_t errand, Now const& now) const
    {
        std::uint32_t const failed = failedMs[static_cast<std::size_t>(ERRANDS[errand].kind)];
        if (failed && now.Ms32() - failed < WAIT_MS)
            return true;
        if (!SameMissed(errand, now.level))
            return false;
        std::uint64_t const price = ERRANDS[errand].price;
        if (repeats >= 1 && (!price || now.gold < price))
            return true;
        return now.Ms32() - lastMs < WorldTravel::StuckAvoidMs(WAIT_MS, repeats);
    }
};

// The lists of nodes as GoalInterface.h had them until CN24b1: a failed order's node was a block among the goals' (one
// list, one log), its cause here in bits 32 to 39 of the key; a judged danger had its own list of 8
struct OldNodes
{
    static constexpr std::uint64_t NODE_BLOCK = OldBlocks::ORDER_KEY | 1ULL << 62;
    static constexpr std::size_t MAX_DANGER = 8;

    struct DangerSeen
    {
        Planner::DangerNode entry;
        std::uint32_t sinceMs{0};
    };
    std::vector<DangerSeen> danger;

    static bool IsNode(std::uint64_t key, std::uint32_t node)
    {
        return (key & NODE_BLOCK) == NODE_BLOCK && static_cast<std::uint32_t>(key) == node;
    }

    void NoteDanger(Planner::DangerNode const& entry, std::uint32_t nowMs)
    {
        std::erase_if(danger, [&entry](DangerSeen const& seen) { return seen.entry.node == entry.node; });
        if (danger.size() >= MAX_DANGER)
            danger.erase(danger.begin());
        danger.push_back({entry, nowMs});
    }

    void ClearHeld(Planner::DangerNode const& taken)
    {
        std::erase_if(danger,
                      [&taken](DangerSeen const& seen)
                      {
                          return seen.entry.node == taken.node && taken.strength &&
                                 EliteQuest::StrengthAt(taken.strength, taken.level, seen.entry.level) >=
                                     seen.entry.strength;
                      });
    }

    void Lapse(std::uint8_t level, std::uint32_t nowMs)
    {
        std::erase_if(
            danger, [&](DangerSeen const& seen) { return seen.entry.level < level || nowMs - seen.sinceMs >= BLOCK; });
    }

    void Remember(OldBlocks& blocks, std::uint32_t node, GA::OrderFail cause, std::uint64_t log, std::uint32_t nowMs)
    {
        if (cause == GA::OrderFail::Danger && std::any_of(danger.begin(), danger.end(), [node](DangerSeen const& seen)
                                                          { return seen.entry.node == node; }))
            return;
        if (blocks.log == log)
            std::erase_if(blocks.blocks, [node](OldBlocks::Block const& block) { return IsNode(block.key, node); });
        blocks.Write(NODE_BLOCK | static_cast<std::uint64_t>(cause) << 32 | node, log, nowMs);
    }

    Planner::NodeMemory Read(OldBlocks const& blocks, std::uint64_t log, std::uint32_t nowMs) const
    {
        Planner::NodeMemory memory;
        for (DangerSeen const& seen : danger)
            memory.danger.push_back(seen.entry);
        if (blocks.log == log)
            for (OldBlocks::Block const& block : blocks.blocks)
                if ((block.key & NODE_BLOCK) == NODE_BLOCK && OldBlocks::Holds(block, nowMs))
                    ((block.key >> 32 & 0xFF) == static_cast<std::uint64_t>(GA::OrderFail::Dry) ? memory.dry
                                                                                                : memory.shut)
                        .push_back(static_cast<std::uint32_t>(block.key));
        std::sort(memory.dry.begin(), memory.dry.end());
        std::sort(memory.shut.begin(), memory.shut.end());
        std::sort(memory.danger.begin(), memory.danger.end(),
                  [](Planner::DangerNode const& a, Planner::DangerNode const& b) { return a.node < b.node; });
        return memory;
    }
};

// The lists of quests as QuestAside.h and QuestAway.h had them until CN24b2. The rounds that fill them are the real
// code
struct OldQuests
{
    struct Aside
    {
        std::uint32_t quest{0};
        std::uint8_t level{0};
        std::uint32_t progress{0};
        bool danger{false};
        std::uint64_t sinceMs{0};
    };
    struct Hold
    {
        std::uint32_t quest{0};
        std::uint32_t progress{0};
        std::uint64_t untilMs{0};
    };
    struct Away
    {
        std::uint32_t quest{0};
        std::uint32_t strikes{0};
        std::uint64_t untilMs{0};
    };
    std::vector<Aside> aside;
    std::vector<Hold> holds;
    std::vector<Away> away;

    template <typename List>
    static void Drop(List& list, std::uint32_t quest)
    {
        std::erase_if(list, [quest](auto const& one) { return one.quest == quest; });
    }

    bool IsAside(std::uint32_t quest) const
    {
        return std::any_of(aside.begin(), aside.end(), [quest](Aside const& one) { return one.quest == quest; });
    }

    void SetAside(std::uint32_t quest, bool danger, Now const& now)
    {
        if (IsAside(quest))
            return;
        Drop(holds, quest);
        aside.push_back({quest, now.level, now.progress[quest], danger, now.ms});
    }

    void HoldFor(std::uint32_t quest, std::uint64_t holdMs, Now const& now)
    {
        Drop(holds, quest);
        holds.push_back({quest, now.progress[quest], now.ms + holdMs});
    }

    // True: the third in a row
    bool EnderAway(std::uint32_t quest, std::uint64_t backMs, Now const& now)
    {
        auto const found =
            std::find_if(away.begin(), away.end(), [quest](Away const& one) { return one.quest == quest; });
        std::uint32_t const strikes = found == away.end() ? 1 : found->strikes + 1;
        Drop(away, quest);
        if (strikes >= 3)
            return true;
        away.push_back({quest, strikes, now.ms + std::min<std::uint64_t>(backMs, BLOCK)});
        return false;
    }

    std::vector<std::uint32_t> Read(Now const& now)
    {
        std::erase_if(aside,
                      [&now](Aside const& one)
                      {
                          return one.quest == now.goneQuest || now.progress[one.quest] != one.progress ||
                                 now.level > one.level || (one.danger && now.ms - one.sinceMs >= BLOCK);
                      });
        Drop(holds, now.goneQuest);
        Drop(away, now.goneQuest);
        std::vector<std::uint32_t> quests;
        for (Aside const& one : aside)
            quests.push_back(one.quest);
        for (Hold const& one : holds)
            if (one.untilMs > now.ms && now.progress[one.quest] == one.progress)
                quests.push_back(one.quest);
        for (Away const& one : away)
            if (one.untilMs > now.ms)
                quests.push_back(one.quest);
        return quests;
    }
};

struct OldSide
{
    GA::BotGoals goals;
    OldBlocks blocks;
    OldNodes nodes;
    OldQuests quests;
    OldErrands errands;

    // The verdict of a third ender away. `event.sameDanger` is written for the other sides
    bool Tell(Event& event, Now const& now)
    {
        std::uint32_t const ms = now.Ms32();
        switch (event.kind)
        {
            case EventKind::Order:
                EndOrder(event, now);
                break;
            case EventKind::GoalProgress:
                if (event.logChanges)
                    blocks.Lift(now.log);
                break;
            case EventKind::GoalRefused:
                if (!blocks.MayStart(KeyOf(event.index), now.log, ms))
                    break;  // it was not started
                [[fallthrough]];
            case EventKind::GoalFailed:
            case EventKind::GoalCaught:
                blocks.Write(KeyOf(event.index), now.log, ms);
                break;
            case EventKind::GivesNothing:
                if (event.viaStalls)
                {
                    for (std::uint32_t i = 0; i < QA::ASIDE_STALLS && !quests.IsAside(event.quest); ++i)
                        if (QA::NoteStallEnd(goals.questRounds, event.quest, now.progress[event.quest]))
                            quests.SetAside(event.quest, false, now);
                }
                else
                    Empty(event.quest, std::nullopt, now);
                break;
            case EventKind::TargetsDead:
            {
                constexpr std::uint64_t LONG_RESPAWN = 1000ULL * 24 * 60 * MINUTE;  // twice of it never passes here
                Empty(event.quest, QA::Respawn{*event.backMs - QA::RESPAWN_MARGIN_MS, LONG_RESPAWN, true}, now);
                break;
            }
            case EventKind::EnderAway:
                return quests.EnderAway(event.quest, *event.backMs, now);
            case EventKind::HandedIn:
                OldQuests::Drop(quests.away, event.quest);
                break;
            case EventKind::ErrandFailed:
                errands.Fail(event.index, event.tripDeaths, now);
                break;
            case EventKind::ErrandDone:
                errands.Done(event.index, now);
                break;
            case EventKind::ErrandRefused:
                errands.Miss(event.index, now);
                break;
            case EventKind::Credit:
                nodes.ClearHeld({event.node, event.fight.strength, event.fight.level});
                break;
            case EventKind::SeenAlive:
                QA::NoteAlive(goals.questRounds, event.quest, now.ms);
                break;
            case EventKind::Reset:
                goals = {};
                blocks = {};
                nodes = {};
                quests = {};
                errands = {};
                break;
            default:
                break;
        }
        return false;
    }

    // What the planner does before it reads its memory (PlannerFill.cpp)
    void Settle(Now const& now)
    {
        nodes.Lapse(now.level, now.Ms32());
        std::erase_if(goals.questRounds, [&now](QA::Round const& round) { return round.quest == now.goneQuest; });
        _heldQuests = quests.Read(now);
        _memory = nodes.Read(blocks, now.log, now.Ms32());
    }

    bool Refuses(Question const& question, Now const& now, Strengths const& strengths) const
    {
        std::uint32_t const id = static_cast<std::uint32_t>(question.subject.id);
        switch (question.subject.kind)
        {
            case SubjectKind::Node:
            {
                Planner::QuestOrder order;
                order.node = id;
                order.word =
                    question.side == Side::HandIn ? Planner::QuestOrderWord::HandIn : Planner::QuestOrderWord::Field;
                EliteQuest::Party const& side = question.side == Side::Party ? strengths.party : strengths.lone;
                return GA::Remembered(_memory, order) ||
                       (question.side != Side::HandIn && Planner::NodeRoute::Unheld(_memory.danger, side, id));
            }
            case SubjectKind::Quest:
                return std::find(_heldQuests.begin(), _heldQuests.end(), id) != _heldQuests.end();
            case SubjectKind::Goal:
                return !blocks.MayStart(question.subject.id, now.log, now.Ms32());
            default:
                return errands.Waits(id - 1, now);
        }
    }

private:
    Planner::NodeMemory _memory;
    std::vector<std::uint32_t> _heldQuests;

    void Empty(std::uint32_t quest, std::optional<QA::Respawn> const& respawn, Now const& now)
    {
        if (quests.IsAside(quest))
            return;
        QA::EmptyAnswer answer;
        if (QA::NoteEmptyNode(
                goals.questRounds, quest, CAMP_NODE + quest, [quest]
                { return std::vector<std::uint32_t>{CAMP_NODE + quest}; }, [&respawn](std::vector<std::uint32_t> const&)
                { return respawn; }, 0, now.ms, now.progress[quest], answer))
            quests.SetAside(quest, false, now);
        if (answer.holdMs)
            quests.HoldFor(quest, answer.holdMs, now);
    }

    // As OnOrderEnd, AnswerSpot (PlannerOrders.cpp) and awareness's judgement before them
    void EndOrder(Event& event, Now const& now)
    {
        Planner::QuestOrderEnd const end = event.cause == Cause::Dry      ? Planner::QuestOrderEnd::Dry
                                           : event.cause == Cause::Danger ? Planner::QuestOrderEnd::Danger
                                                                          : Planner::QuestOrderEnd::Time;
        bool const reached = event.cause != Cause::NotReached;
        GA::BotSpot const at{1, event.secondSpot ? 100.0f : 0.0f, 0.0f};
        GA::OrderFail const cause = GA::FailOfEnd(end, reached);
        GA::NoteRouteStart(goals, at, now.log);
        if (event.fight.strength && !event.heldUnhurt)
            nodes.NoteDanger({event.node, event.fight.strength, event.fight.level}, now.Ms32());
        GA::SpotEnd const spot = GA::SpotEndOf(goals, cause, event.refusedHere, event.node, at, now.log, now.ms);
        event.sameDanger = spot == GA::SpotEnd::SameDanger;
        if (event.sameDanger)
            for (std::uint32_t const quest : event.quests)
                quests.SetAside(quest, true, now);
        bool const judged = event.fight.strength != 0;
        if (GA::RemembersNode(spot, judged))
            nodes.Remember(blocks, event.node, cause, now.log, now.Ms32());
    }
};

// ---- The book, with the mutants the plan lists ----

enum class Mutant : std::uint8_t
{
    None,
    LogFrees,
    ForeignCredit,
    LevelIgnored,
    NoDoubling,
    EmptyDoubles,
    NoTop,
    SuccessKept,
    DangerShutsHandIn,
    DangerBindsStrongParty,
    DangerSetsAside,
    ResetClears,
    ExpiredRefuses,
    NewestOut,
    NeighbourRefused,
    NoKeyWithoutNode,
    FirstPauseKept,
    OneCause,
    UnjudgedUnwritten,
    DangerBindsStrongLone,
    LeftLogKept,
    DeadIgnoreCredit,
    QuestHandInShut,
    Count
};

constexpr std::array<char const*, static_cast<std::size_t>(Mutant::Count)> MUTANT_NAMES = {
    "none",
    "a log change frees",
    "a credit of another quest frees",
    "the level is ignored",
    "no doubling",
    "dry and dead targets double",
    "no 80-minute top",
    "a success is not forgotten",
    "danger shuts a hand-in",
    "danger binds a strong party",
    "danger sets the quest aside",
    "a reset clears",
    "an expired entry still refuses",
    "the newest is pushed out",
    "the neighbour node is refused",
    "an order without a node writes nothing",
    "a new failure keeps the first pause",
    "the newest cause wins",
    "unjudged beside judged is not written",
    "danger binds a strong lone bot",
    "a quest that left is kept",
    "dead targets ignore a credit",
    "a set-aside shuts the hand-in"};

struct NewSide
{
    FB::Book book;
    Mutant mutant{Mutant::None};

    bool Tell(Event const& event, Now const& now)
    {
        switch (event.kind)
        {
            case EventKind::Order:
            {
                if (event.refusedHere)
                    break;
                FB::Failure failure = FailureOf({SubjectKind::Node, event.node}, event.cause, now);
                failure.quests = event.quests;
                failure.fight = event.fight;
                failure.heldUnhurt = event.heldUnhurt;
                if (event.cause == Cause::Dry && event.backMs)
                    failure.endsMs = now.ms + *event.backMs;
                Add(failure, now);
                if (mutant == Mutant::DangerSetsAside && event.cause == Cause::Danger)
                    for (std::uint32_t const quest : event.quests)
                        Add(FailureOf({SubjectKind::Quest, quest}, Cause::GivesNothing, now), now);
                break;
            }
            case EventKind::GoalRefused:
                if (FB::RefusedBy(book, {SubjectKind::Goal, KeyOf(event.index)},
                                  {LevelOf(now), FB::Question::Work, false, {}}, now.ms))
                    break;  // it was not started
                [[fallthrough]];
            case EventKind::GoalFailed:
            case EventKind::GoalCaught:
                if (event.kind == EventKind::GoalCaught)
                    Success({SubjectKind::Goal, KeyOf(event.index)});
                Add(FailureOf({SubjectKind::Goal, KeyOf(event.index)}, Cause::GoalStalled, now), now);
                break;
            case EventKind::GoalProgress:
                Success({SubjectKind::Goal, KeyOf(event.index)});
                break;
            case EventKind::GivesNothing:
                Add(FailureOf({SubjectKind::Quest, event.quest}, Cause::GivesNothing, now), now);
                break;
            case EventKind::TargetsDead:
            case EventKind::EnderAway:
            {
                bool const ender = event.kind == EventKind::EnderAway;
                Subject const quest{SubjectKind::Quest, event.quest};
                FB::Failure failure = FailureOf(quest, ender ? Cause::EnderAway : Cause::TargetsDead, now);
                failure.endsMs = now.ms + *event.backMs;
                bool const giveUp = Add(failure, now).giveUp;
                if (giveUp)  // from here on the list of quests given up holds it
                    FB::Success(book, quest, FB::Question::HandIn);
                return giveUp;
            }
            case EventKind::HandedIn:
                Success({SubjectKind::Quest, event.quest}, FB::Question::HandIn);
                Success({SubjectKind::Node, event.node}, FB::Question::HandIn);
                break;
            case EventKind::ErrandFailed:
            case EventKind::ErrandRefused:
            {
                FB::Failure failure = FailureOf({SubjectKind::Errand, event.index + 1}, Cause::ErrandFailed, now);
                std::uint64_t const price = ERRANDS[event.index].price;
                failure.price = now.gold < price ? price : 0;
                Add(failure, now);
                break;
            }
            case EventKind::ErrandDone:
                Success({SubjectKind::Errand, event.index + 1});
                break;
            case EventKind::Credit:
            {
                std::vector<FB::Entry> const before = book.entries;
                for (std::uint32_t quest = 1; quest <= QUESTS; ++quest)
                    if (quest == event.quest || mutant == Mutant::ForeignCredit)
                        FB::Credit(book, quest, now.ms);
                if (mutant == Mutant::DeadIgnoreCredit)
                    for (FB::Entry const& entry : before)
                        if (entry.cause == Cause::TargetsDead && entry.subject.id == event.quest)
                            book.entries.push_back(entry);
                if (event.node)
                    Success({SubjectKind::Node, event.node}, FB::Question::Work, event.fight);
                break;
            }
            case EventKind::SeenAlive:
                FB::SeenAlive(book, {SubjectKind::Node, event.node}, now.ms);
                FB::SeenAlive(book, {SubjectKind::Quest, event.quest}, now.ms);
                break;
            case EventKind::Level:
                if (event.viaStalls)  // else the book hears of it by the next question alone
                    FB::Level(book, LevelOf(now));
                break;
            case EventKind::Gold:
                FB::Gold(book, now.gold, now.ms);
                break;
            case EventKind::QuestLeft:
                if (mutant != Mutant::LeftLogKept)
                    FB::LeftLog(book, event.quest);
                break;
            case EventKind::Reset:
                if (mutant == Mutant::ResetClears)
                    book = {};
                break;
            default:
                break;
        }
        if (mutant == Mutant::LogFrees && event.logChanges)
            std::erase_if(
                book.entries, [](FB::Entry const& entry)
                { return entry.subject.kind == SubjectKind::Node || entry.subject.kind == SubjectKind::Goal; });
        return false;
    }

    bool Refuses(Question const& question, Now const& now, Strengths const& strengths) const
    {
        FB::Asker asker;
        asker.level = LevelOf(now);
        bool const asWork = mutant == Mutant::QuestHandInShut && question.subject.kind == SubjectKind::Quest;
        asker.question = question.side == Side::HandIn && !asWork ? FB::Question::HandIn : FB::Question::Work;
        asker.inParty = question.side == Side::Party;
        asker.side = asker.inParty ? strengths.party : strengths.lone;
        std::uint64_t const ms = mutant == Mutant::ExpiredRefuses ? now.ms - 1 : now.ms;
        if (FB::RefusedBy(book, question.subject, asker, ms))
            return true;
        if (question.subject.kind != SubjectKind::Node)
            return false;
        if (mutant == Mutant::NeighbourRefused)
            return FB::RefusedBy(book, {SubjectKind::Node, question.subject.id + 1}, asker, ms) != nullptr;
        bool const shutsMore = (mutant == Mutant::DangerShutsHandIn && question.side == Side::HandIn) ||
                               (mutant == Mutant::DangerBindsStrongParty && question.side == Side::Party) ||
                               (mutant == Mutant::DangerBindsStrongLone && question.side == Side::Lone);
        return shutsMore && std::any_of(book.entries.begin(), book.entries.end(),
                                        [&](FB::Entry const& entry)
                                        {
                                            return entry.subject == question.subject && entry.cause == Cause::Danger &&
                                                   entry.fight.strength &&
                                                   FB::PhaseOf(entry, asker.level, ms) == FB::Phase::Live;
                                        });
    }

    FB::Added Add(FB::Failure const& failure, Now const& now)
    {
        bool const unjudged = failure.cause == Cause::Danger && !failure.fight.strength;
        Cause const cause = unjudged ? Cause::DangerUnjudged : failure.cause;
        auto const holds = [&](Cause held)
        {
            return std::any_of(book.entries.begin(), book.entries.end(),
                               [&](FB::Entry const& entry)
                               {
                                   return entry.subject == failure.subject && entry.cause == held &&
                                          FB::PhaseOf(entry, failure.level, now.ms) == FB::Phase::Live;
                               });
        };
        if ((mutant == Mutant::NoKeyWithoutNode && cause == Cause::OrderInPlace) ||
            (mutant == Mutant::FirstPauseKept && holds(cause)) ||
            (mutant == Mutant::UnjudgedUnwritten && unjudged && holds(Cause::Danger)))
            return {};
        bool const doubles = FB::RowOf(cause).pause == FB::Pause::Doubles;
        if (mutant == Mutant::NoDoubling && doubles)
            std::erase_if(book.entries,
                          [&](FB::Entry const& entry)
                          {
                              return entry.subject == failure.subject && entry.cause == cause &&
                                     FB::PhaseOf(entry, failure.level, now.ms) == FB::Phase::Repeat;
                          });
        FB::Added const added = FB::Add(book, failure, now.ms);
        if (!added.written)
            return added;
        if (mutant == Mutant::OneCause)
            std::erase_if(book.entries, [&](FB::Entry const& entry)
                          { return entry.subject == failure.subject && entry.cause != cause; });
        FB::Entry& entry = book.entries.back();
        bool const empty = cause == Cause::Dry || cause == Cause::TargetsDead;
        if ((mutant == Mutant::EmptyDoubles && empty) || (mutant == Mutant::NoTop && doubles))
            entry.untilMs = now.ms + (static_cast<std::uint64_t>(FB::FIRST_PAUSE_MS) << std::min(added.repeats, 20u));
        if (mutant == Mutant::NewestOut && added.evicted)
        {
            book.entries.erase(book.entries.end() - 2);
            book.entries.insert(book.entries.begin(), *added.evicted);
        }
        return added;
    }

private:
    std::uint8_t LevelOf(Now const& now) const { return mutant == Mutant::LevelIgnored ? 1 : now.level; }

    FB::Failure FailureOf(Subject const& subject, Cause cause, Now const& now) const
    {
        FB::Failure failure;
        failure.subject = subject;
        failure.cause = cause;
        failure.level = LevelOf(now);
        return failure;
    }

    void Success(Subject const& subject, FB::Question question = FB::Question::Work, Fight won = {})
    {
        if (mutant != Mutant::SuccessKept)
            FB::Success(book, subject, question, won);
    }
};

// ---- The reference: each rule in its old and its new form ----

enum class Rule : std::uint8_t
{
    Log,
    EmptyCamp,
    Level,
    Doubling,
    ErrandPause,
    NoEndlessHold,
    Success,
    QuestStays,
    FieldOnly,
    Reset,
    ManyErrands,
    Size,
    TwoCauses,
    QuestHandIn,
    Count
};

constexpr std::size_t RULES = static_cast<std::size_t>(Rule::Count);
constexpr std::size_t CLASSES = static_cast<std::size_t>(Rule::TwoCauses);
constexpr std::array<char const*, RULES> RULE_NAMES = {
    "D1 log",           "D2 empty camp",      "D3 level",      "D4 doubling", "D5 errand",        "D6 no endless hold",
    "D7 success",       "D8 quest stays",     "D9 field only", "D10 reset",   "D11 many errands", "D12 size",
    "CN.59 two causes", "CN.63 quest hand-in"};

struct Reference
{
    explicit Reference(std::size_t newRules) : _newRules(newRules) {}

    bool Tell(Event const& event, Now const& now)
    {
        Settle(now);
        switch (event.kind)
        {
            case EventKind::Order:
                EndOrder(event, now);
                break;
            case EventKind::GoalRefused:
                if (Holds({SubjectKind::Goal, KeyOf(event.index)}, now))
                    break;  // it was not started
                [[fallthrough]];
            case EventKind::GoalFailed:
            case EventKind::GoalCaught:
                if (event.kind == EventKind::GoalCaught)
                    Drop([&](Record const& one) { return one.subject.id == KeyOf(event.index); });
                WriteBlock(Make(Store::Block, {SubjectKind::Goal, KeyOf(event.index)}, Cause::GoalStalled, now), now);
                break;
            case EventKind::GoalProgress:
                if (New(Rule::Success))
                    Drop([&](Record const& one) { return one.subject.id == KeyOf(event.index); });
                if (!New(Rule::Log) && event.logChanges)
                {
                    bool const newer = _blocksLog == now.log;
                    Drop([&](Record const& one)
                         { return one.store == Store::Block && (!newer || one.subject.kind == SubjectKind::Goal); });
                }
                break;
            case EventKind::GivesNothing:
                WriteAside(event.quest, Cause::GivesNothing, now);
                break;
            case EventKind::TargetsDead:
                if (New(Rule::TwoCauses) || !IsAside(event.quest))
                {
                    Record hold = Make(Store::Hold, {SubjectKind::Quest, event.quest}, Cause::TargetsDead, now);
                    hold.backMs = event.backMs;
                    Write(hold, now);
                }
                break;
            case EventKind::EnderAway:
            {
                Subject const quest{SubjectKind::Quest, event.quest};
                Record away = Make(Store::Away, quest, Cause::EnderAway, now);
                away.backMs = event.backMs;
                bool const third = Write(away, now) >= 2;
                if (third)
                    Drop([&](Record const& one) { return one.subject == quest; });
                return third;
            }
            case EventKind::HandedIn:
                Drop([&](Record const& one) { return one.subject == Subject{SubjectKind::Quest, event.quest}; });
                if (New(Rule::Success))
                    Drop(
                        [&](Record const& one)
                        {
                            return one.subject == Subject{SubjectKind::Node, event.node} &&
                                   one.cause == Cause::NotReached;
                        });
                break;
            case EventKind::ErrandFailed:
                // A trip ended by its deaths stamps no kind, but a bag trip's does
                if (!event.tripDeaths || ERRANDS[event.index].kind != Goals::GoalKind::Errand)
                    _kindFailedMs[static_cast<std::size_t>(ERRANDS[event.index].kind)] = now.ms;
                [[fallthrough]];
            case EventKind::ErrandRefused:
            {
                Record errand = Make(Store::Errand, {SubjectKind::Errand, event.index + 1}, Cause::ErrandFailed, now);
                errand.price = ERRANDS[event.index].price;
                errand.lacked = now.gold < errand.price;
                if (!New(Rule::ManyErrands))
                    Drop([&](Record const& one)
                         { return one.store == Store::Errand && one.subject != errand.subject; });
                Write(errand, now);
                break;
            }
            case EventKind::ErrandDone:
                _kindFailedMs[static_cast<std::size_t>(ERRANDS[event.index].kind)].reset();
                Drop([&](Record const& one) { return one.subject == Subject{SubjectKind::Errand, event.index + 1}; });
                break;
            case EventKind::Credit:
                Credit(event, now);
                break;
            case EventKind::SeenAlive:
                if (New(Rule::EmptyCamp))
                    for (Record& one : _records)
                        if ((one.cause == Cause::Dry && one.subject.id == event.node) ||
                            (one.cause == Cause::TargetsDead && one.subject.id == event.quest))
                            one.untilMs = std::min(one.untilMs, now.ms);
                break;
            case EventKind::Gold:
                if (New(Rule::NoEndlessHold))
                    for (Record& one : _records)
                        if (one.store == Store::Errand && one.lacked && now.gold >= one.price)
                            one.untilMs = std::min(one.untilMs, now.ms);
                break;
            case EventKind::QuestLeft:
                Drop([&](Record const& one) { return one.subject == Subject{SubjectKind::Quest, event.quest}; });
                break;
            case EventKind::Reset:
                if (!New(Rule::Reset))
                {
                    _records.clear();
                    _kindFailedMs = {};
                }
                break;
            default:
                break;
        }
        return false;
    }

    bool Refuses(Question const& question, Now const& now, Strengths const& strengths) const
    {
        if (question.subject.kind == SubjectKind::Errand && !New(Rule::ErrandPause))
        {
            std::optional<std::uint64_t> const& failed =
                _kindFailedMs[static_cast<std::size_t>(ERRANDS[question.subject.id - 1].kind)];
            if (failed && now.ms < *failed + 5 * MINUTE)
                return true;
        }
        return std::any_of(
            _records.begin(), _records.end(), [&](Record const& one)
            { return one.subject == question.subject && Live(one, now) && Shuts(one, question.side, strengths); });
    }

private:
    enum class Store : std::uint8_t
    {
        Block,   // Stalled
        Judged,  // DangerSeen
        Aside,
        Hold,
        Away,
        Errand
    };

    struct Record
    {
        Store store{Store::Block};
        Subject subject;
        Cause cause{Cause::Dry};
        std::vector<std::uint32_t> quests;
        std::uint8_t level{0};
        Fight fight;
        std::uint64_t price{0};
        bool lacked{false};
        std::optional<std::uint64_t> backMs;
        std::uint64_t sinceMs{0};
        std::uint64_t untilMs{0};
        std::uint64_t pauseMs{0};
        std::uint32_t repeats{0};
    };

    std::size_t _newRules;
    std::vector<Record> _records;  // oldest first
    std::uint64_t _blocksLog{0};
    std::array<std::optional<std::uint64_t>, static_cast<std::size_t>(Goals::GoalKind::Count)> _kindFailedMs;

    bool New(Rule rule) const { return static_cast<std::size_t>(rule) < _newRules; }

    template <typename Gone>
    void Drop(Gone const& gone)
    {
        std::erase_if(_records, gone);
    }

    static Record Make(Store store, Subject const& subject, Cause cause, Now const& now)
    {
        Record one;
        one.store = store;
        one.subject = subject;
        one.cause = cause;
        one.level = now.level;
        return one;
    }

    bool Outgrown(Record const& one, Now const& now) const
    {
        bool const byLevel =
            New(Rule::Level) || one.store == Store::Judged || one.store == Store::Aside || one.store == Store::Errand;
        return byLevel && now.level > one.level;
    }

    bool Live(Record const& one, Now const& now) const
    {
        if (Outgrown(one, now) || (one.store == Store::Block && !New(Rule::Log) && _blocksLog != now.log))
            return false;
        bool const untilGold = one.store == Store::Errand && !New(Rule::NoEndlessHold) && one.repeats &&
                               (!one.price || now.gold < one.price);
        return untilGold || now.ms < one.untilMs;
    }

    bool Holds(Subject const& subject, Now const& now) const
    {
        return std::any_of(_records.begin(), _records.end(),
                           [&](Record const& one) { return one.subject == subject && Live(one, now); });
    }

    // Set aside, for whatever cause: the old list has one entry per quest
    bool IsAside(std::uint32_t quest) const
    {
        return std::any_of(_records.begin(), _records.end(),
                           [quest](Record const& one) { return one.store == Store::Aside && one.subject.id == quest; });
    }

    void Settle(Now const& now)
    {
        Drop(
            [&](Record const& one)
            {
                if (Outgrown(one, now))
                    return true;
                if (Live(one, now))
                    return false;
                if (one.store == Store::Aside && one.cause == Cause::Danger)
                    return true;
                return New(Rule::Success) && one.store != Store::Away && now.ms >= one.sinceMs + 2 * one.pauseMs;
            });
    }

    std::uint64_t PauseOf(Record const& one) const
    {
        std::uint64_t const respawn = std::min<std::uint64_t>(one.backMs.value_or(BLOCK), BLOCK);
        std::uint64_t const doubled = static_cast<std::uint64_t>(BLOCK) << std::min(one.repeats, 3u);
        switch (one.store)
        {
            case Store::Hold:
            case Store::Away:
                return respawn;
            case Store::Errand:
                return New(Rule::ErrandPause) ? doubled : doubled / 2;
            case Store::Aside:
                if (one.cause == Cause::Danger)
                    return BLOCK;
                if (!New(Rule::NoEndlessHold))
                    return NEVER;
                break;
            default:
                if (one.cause == Cause::Dry)
                    return New(Rule::EmptyCamp) ? respawn : BLOCK;
                break;
        }
        return New(Rule::Doubling) ? doubled : BLOCK;
    }

    // Writes the failure; its repeats
    std::uint32_t Write(Record one, Now const& now)
    {
        // Danger judged and danger not judged at one node are two records with one count
        std::vector<Record> priors;
        std::copy_if(_records.begin(), _records.end(), std::back_inserter(priors),
                     [&](Record const& other) { return other.subject == one.subject && other.cause == one.cause; });
        if (!priors.empty())
        {
            bool const counts =
                std::none_of(priors.begin(), priors.end(), [&](Record const& other) { return Live(other, now); }) ||
                one.store == Store::Away || (one.store == Store::Errand && !New(Rule::ErrandPause));
            for (Record const& prior : priors)
                one.repeats = std::max(one.repeats, prior.repeats);
            one.repeats += counts ? 1 : 0;
            Drop([&](Record const& other)
                 { return other.subject == one.subject && other.cause == one.cause && other.store == one.store; });
        }
        MakeRoom(one.store, now);
        one.sinceMs = now.ms;
        one.pauseMs = PauseOf(one);
        one.untilMs = one.pauseMs == NEVER ? NEVER : now.ms + one.pauseMs;
        _records.push_back(one);
        return one.repeats;
    }

    void MakeRoom(Store store, Now const& now)
    {
        if (New(Rule::Size))
        {
            if (_records.size() < 32)
                return;
            auto const over =
                std::find_if(_records.begin(), _records.end(), [&](Record const& one) { return !Live(one, now); });
            _records.erase(over == _records.end() ? _records.begin() : over);
            return;
        }
        if (store != Store::Block && store != Store::Judged)
            return;
        auto const sameList = [&](Record const& one) { return one.store == store && Live(one, now); };
        if (std::count_if(_records.begin(), _records.end(), sameList) >= 8)
            _records.erase(std::find_if(_records.begin(), _records.end(), sameList));
    }

    // The old list belongs to one log and holds one entry per key
    void WriteBlock(Record const& one, Now const& now)
    {
        if (!New(Rule::Log) && _blocksLog != now.log)
            Drop([](Record const& other) { return other.store == Store::Block; });
        _blocksLog = now.log;
        if (!New(Rule::TwoCauses))
            Drop([&](Record const& other)
                 { return other.store == Store::Block && other.subject == one.subject && other.cause != one.cause; });
        Write(one, now);
    }

    void WriteAside(std::uint32_t quest, Cause cause, Now const& now)
    {
        if (!New(Rule::TwoCauses))
        {
            // An aside without an end has no pause to renew
            bool const renews = New(Rule::NoEndlessHold) && cause == Cause::GivesNothing;
            if (std::any_of(_records.begin(), _records.end(),
                            [&](Record const& one)
                            {
                                return one.store == Store::Aside && one.subject.id == quest && Live(one, now) &&
                                       !(renews && one.cause == cause);
                            }))
                return;
            Drop([&](Record const& one) { return one.store == Store::Hold && one.subject.id == quest; });
        }
        Write(Make(Store::Aside, {SubjectKind::Quest, quest}, cause, now), now);
    }

    void EndOrder(Event const& event, Now const& now)
    {
        if (event.sameDanger && !New(Rule::QuestStays))
            for (std::uint32_t const quest : event.quests)
                WriteAside(quest, Cause::Danger, now);
        if (event.refusedHere || event.heldUnhurt)
            return;
        Subject const node{SubjectKind::Node, event.node};
        Record one = Make(event.fight.strength ? Store::Judged : Store::Block, node, event.cause, now);
        one.quests = event.quests;
        one.fight = event.fight;
        one.backMs = event.cause == Cause::Dry ? event.backMs : std::nullopt;
        if (one.store == Store::Judged)
        {
            Write(one, now);
            return;
        }
        bool const judgedBefore =
            std::any_of(_records.begin(), _records.end(), [&](Record const& other)
                        { return other.store == Store::Judged && other.subject == node && Live(other, now); });
        if (event.cause == Cause::Danger && judgedBefore && !New(Rule::TwoCauses))
            return;
        WriteBlock(one, now);
    }

    void Credit(Event const& event, Now const& now)
    {
        Subject const quest{SubjectKind::Quest, event.quest};
        Drop([&](Record const& one)
             { return one.subject == quest && (one.store == Store::Aside || one.store == Store::Hold); });
        if (New(Rule::Log))
            for (Record& one : _records)
                if ((one.cause == Cause::Danger || one.cause == Cause::NotReached) &&
                    std::find(one.quests.begin(), one.quests.end(), event.quest) != one.quests.end())
                    one.untilMs = std::min(one.untilMs, now.ms);
        if (!event.node)
            return;
        Drop(
            [&](Record const& one)
            {
                if (one.subject != Subject{SubjectKind::Node, event.node})
                    return false;
                if (!one.fight.strength)
                    return New(Rule::Success);
                return event.fight.strength && EliteQuest::StrengthAt(event.fight.strength, event.fight.level,
                                                                      one.fight.level) >= one.fight.strength;
            });
    }

    bool Shuts(Record const& one, Side side, Strengths const& strengths) const
    {
        bool const work = one.cause == Cause::GivesNothing || one.cause == Cause::TargetsDead;
        if (work && side == Side::HandIn && New(Rule::QuestHandIn))
            return false;
        if (one.subject.kind != SubjectKind::Node || one.cause == Cause::NotReached)
            return true;
        if (one.cause == Cause::Dry)
            return side != Side::HandIn;
        if (!one.fight.strength)
            return !New(Rule::FieldOnly) || side == Side::Lone;
        if (side == Side::HandIn)
            return false;
        return !EliteQuest::HoldsStrength(side == Side::Lone ? strengths.lone : strengths.party, one.fight.strength,
                                          one.fight.level);
    }
};

// ---- The run ----

std::string Describe(Event const& event, Now const& now)
{
    static constexpr std::array<char const*, 19> NAMES = {
        "order",     "goal failed",   "goal refused",   "goal progress", "gives nothing", "targets dead", "ender away",
        "handed in", "errand failed", "errand refused", "errand done",   "credit",        "loot",         "seen alive",
        "level",     "gold",          "quest left",     "reset",         "clock"};
    std::string text = std::to_string(now.ms / SECOND) + "s " + NAMES[static_cast<std::size_t>(event.kind)];
    text += " node " + std::to_string(event.node) + " quest " + std::to_string(event.quest) + " index " +
            std::to_string(event.index) + " " + FB::RowOf(event.cause).word;
    text += " fight " + std::to_string(event.fight.strength) + (event.heldUnhurt ? " held" : "") +
            (event.sameDanger ? " same" : "") + (event.logChanges ? " log" : "");
    return text + " level " + std::to_string(now.level) + " gold " + std::to_string(now.gold);
}

std::string Describe(Question const& question, bool old, bool book)
{
    return "kind " + std::to_string(static_cast<int>(question.subject.kind)) + " id " +
           std::to_string(question.subject.id & 0xFFFFFF) + " side " + std::to_string(static_cast<int>(question.side)) +
           (old ? " old shut" : " old open") + (book ? " book shut" : " book open");
}

struct Totals
{
    std::uint64_t questions{0};
    std::uint64_t differences{0};
    std::uint64_t oldWrong{0};   // the reference with all rules old is not the old lists
    std::uint64_t bookWrong{0};  // the reference with all rules new is not the book
    std::uint64_t loops{0};
    std::array<std::uint64_t, RULES> byRule{};
    std::uint64_t unnamedOnly{0};  // differences that only CN.59 or CN.63 explains
};

class Run
{
public:
    Run(std::uint32_t seed, std::uint64_t start, Mutant mutant, Totals& totals)
        : _random{seed}, _totals(totals), _seed(seed), _nodes(seed % 4 == 0 ? 60 : 6)
    {
        _now.ms = start;
        _new.mutant = mutant;
        for (std::size_t rules = 0; rules <= RULES; ++rules)
            _references.emplace_back(rules);
    }

    void Play(std::uint32_t events)
    {
        for (std::uint32_t i = 0; i < events; ++i)
        {
            Event event = Next();
            Step(event);
            if (event.kind == EventKind::QuestLeft)
                _now.goneQuest = 0;  // taken again
        }
        CheckLoop();
    }

private:
    Random _random;
    Totals& _totals;
    std::uint32_t _seed;
    std::uint32_t _nodes;
    Now _now;
    std::uint64_t _lastLog{1};
    std::uint64_t _newestLog{1};
    OldSide _old;
    NewSide _new;
    std::vector<Reference> _references;
    std::optional<Event> _lastFailure;
    std::uint32_t _repeatsLeft{0};

    // Many nodes in little time: the lists run full
    bool Wide() const { return _nodes > 6; }

    Fight RandomFight() { return {500u * (1 + _random.Below(8)), _now.level}; }

    std::uint64_t ClockStep()
    {
        if (Wide() && !_random.OneIn(30))
            return _random.Below(10) * SECOND;
        // To the very end of what is held, now and then
        if (!_new.book.entries.empty() && _random.OneIn(3))
        {
            std::uint64_t const until =
                _new.book.entries[_random.Below(static_cast<std::uint32_t>(_new.book.entries.size()))].untilMs;
            if (until > _now.ms)
                return until - _now.ms;
        }
        std::uint32_t const pick = _random.Below(10);
        if (pick < 6)
            return _random.Below(4 * 60) * SECOND;
        return pick < 9 ? _random.Below(25 * 60) * SECOND : _random.Below(200 * 60) * SECOND;
    }

    bool IsFailure(EventKind kind) const
    {
        return kind == EventKind::Order || kind == EventKind::GoalFailed || kind == EventKind::GoalCaught ||
               kind == EventKind::GivesNothing || kind == EventKind::TargetsDead || kind == EventKind::EnderAway ||
               kind == EventKind::ErrandFailed;
    }

    Event Next()
    {
        // The same failure again and again, each at the end of the one before: the pauses up to their top
        if (_lastFailure && _repeatsLeft)
        {
            --_repeatsLeft;
            if (_repeatsLeft % 2)
            {
                if (!_new.book.entries.empty())
                    _now.ms = std::clamp(_new.book.entries.back().untilMs, _now.ms, _now.ms + LONGEST_PAUSE);
                return {};
            }
            Event again = *_lastFailure;
            again.sameDanger = false;
            if (again.fight.strength)
                again.fight.level = _now.level;
            return again;
        }
        Event event;
        std::uint32_t const pick = _random.Below(100);
        event.node = 1 + _random.Below(_nodes);
        event.quest = 1 + _random.Below(FIELD_QUESTS);
        if (pick < 30)
        {
            event.kind = EventKind::Order;
            event.cause = std::array{Cause::Dry, Cause::Danger, Cause::Danger, Cause::NotReached}[_random.Below(4)];
            event.quests = {event.quest};
            if (_random.OneIn(3))
                event.quests.push_back(event.quest % FIELD_QUESTS + 1);
            event.secondSpot = _random.OneIn(3);
            event.refusedHere = event.cause == Cause::NotReached && _random.OneIn(5);
            if (event.cause == Cause::Danger && !_random.OneIn(3))
            {
                event.fight = RandomFight();
                event.heldUnhurt = _random.OneIn(4);
            }
            if (_random.OneIn(2))
                event.backMs = (3 + _random.Below(20 * 60)) * SECOND;
        }
        else if (pick < 38)
        {
            event.kind = std::array{EventKind::GoalFailed, EventKind::GoalCaught, EventKind::GoalRefused,
                                    EventKind::GoalProgress}[_random.Below(4)];
            event.index = 1 + _random.Below(GOALS);
            event.logChanges = event.kind == EventKind::GoalProgress && _random.OneIn(2);
        }
        else if (pick < 46)
        {
            event.kind = _random.OneIn(2) ? EventKind::GivesNothing : EventKind::TargetsDead;
            event.viaStalls = _random.OneIn(2);
            event.backMs = (3 + _random.Below(20 * 60)) * SECOND;
        }
        else if (pick < 52)
        {
            event.kind = _random.OneIn(6) ? EventKind::HandedIn : EventKind::EnderAway;
            event.quest = FIELD_QUESTS + 1 + _random.Below(QUESTS - FIELD_QUESTS);
            event.logChanges = event.kind == EventKind::HandedIn;
            event.backMs = (3 + _random.Below(20 * 60)) * SECOND;
        }
        else if (pick < 64)
        {
            event.kind = std::array{EventKind::ErrandFailed, EventKind::ErrandFailed, EventKind::ErrandRefused,
                                    EventKind::ErrandDone}[_random.Below(4)];
            event.index = _random.Below(static_cast<std::uint32_t>(ERRANDS.size()));
            event.tripDeaths = event.kind == EventKind::ErrandFailed && _random.OneIn(4);
        }
        else if (pick < 70)
        {
            event.kind = EventKind::Credit;
            event.logChanges = true;
            if (_random.OneIn(4))
                event.node = 0;
            if (_random.OneIn(2))
                event.fight = RandomFight();
        }
        else if (pick < 74)
        {
            event.kind = EventKind::Loot;
            event.logChanges = true;
        }
        else if (pick < 77)
            event.kind = EventKind::SeenAlive;
        else if (pick < 80)
        {
            event.kind = EventKind::Gold;
            _now.gold = _random.Below(12) * 100;
        }
        else if (pick < 81 && (!Wide() || _random.OneIn(5)))
        {
            event.kind = EventKind::Level;
            ++_now.level;
            event.logChanges = _random.OneIn(2);
            event.viaStalls = _random.OneIn(2);
        }
        else if (pick < 82)
        {
            event.kind = EventKind::QuestLeft;
            event.logChanges = true;
            _now.goneQuest = event.quest;
        }
        else if (pick < 83)
            event.kind = EventKind::Reset;
        else
            _now.ms += ClockStep();

        if (event.logChanges)
        {
            // A lost item brings the signature before it back
            std::uint64_t const before = _now.log;
            _now.log = event.kind == EventKind::Loot && _random.OneIn(3) ? _lastLog : ++_newestLog;
            _lastLog = before;
        }
        if (event.kind == EventKind::Credit)
            ++_now.progress[event.quest];
        if (IsFailure(event.kind) && !event.refusedHere)
        {
            _lastFailure = event;
            if (!Wide() && _random.OneIn(25))
                _repeatsLeft = 12;
        }
        return event;
    }

    std::vector<Question> Questions() const
    {
        std::vector<Question> questions;
        for (std::uint32_t node = 1; node <= _nodes; ++node)
            for (Side const side : {Side::Lone, Side::Party, Side::HandIn})
                questions.push_back({{SubjectKind::Node, node}, side});
        for (std::uint32_t quest = 1; quest <= QUESTS; ++quest)
            for (Side const side : {Side::Lone, Side::Party, Side::HandIn})
                if (quest != _now.goneQuest)
                    questions.push_back({{SubjectKind::Quest, quest}, side});
        for (std::uint32_t goal = 1; goal <= GOALS; ++goal)
            questions.push_back({{SubjectKind::Goal, KeyOf(goal)}, Side::Lone});
        for (std::uint32_t errand = 1; errand <= ERRANDS.size(); ++errand)
            questions.push_back({{SubjectKind::Errand, errand}, Side::Lone});
        return questions;
    }

    void Wrong(std::uint64_t& count, char const* what, Event const& event, std::string const& subject)
    {
        constexpr std::uint64_t SHOWN = 3;
        if (count++ < SHOWN && _new.mutant == Mutant::None)
            std::printf("  seed %u: %s: %s after [%s]\n", _seed, what, subject.c_str(), Describe(event, _now).c_str());
    }

    void Step(Event& event)
    {
        // A goal the old list holds is not started, so nothing was refused
        if (event.kind == EventKind::GoalRefused && !_old.blocks.MayStart(KeyOf(event.index), _now.log, _now.Ms32()))
            event.kind = EventKind::Clock;
        bool const oldThird = _old.Tell(event, _now);
        bool const newThird = _new.Tell(event, _now);
        for (std::size_t i = 0; i < _references.size(); ++i)
        {
            if (_new.mutant != Mutant::None && i != 0 && i != RULES)
                continue;  // a mutant is judged by the book's form alone
            bool const third = _references[i].Tell(event, _now);
            if (i == 0 && third != oldThird)
                Wrong(_totals.oldWrong, "third away, old", event, "ender");
            if (i == RULES && third != newThird)
                Wrong(_totals.bookWrong, "third away, book", event, "ender");
        }
        _old.Settle(_now);

        Strengths strengths;
        strengths.lone = {500u * (1 + _random.Below(8)), 0, _now.level, 1};
        strengths.party = {strengths.lone.whole + 500u * _random.Below(6), 0, _now.level, 2};
        if (_random.OneIn(10))
            strengths.party = {};  // unknown: it holds against no judged fight
        for (Question const& question : Questions())
        {
            ++_totals.questions;
            bool const old = _old.Refuses(question, _now, strengths);
            bool const book = _new.Refuses(question, _now, strengths);
            if (_references.front().Refuses(question, _now, strengths) != old)
                Wrong(_totals.oldWrong, "no rule names what the old lists do", event, Describe(question, old, book));
            if (_references.back().Refuses(question, _now, strengths) != book)
                Wrong(_totals.bookWrong, "no rule names what the book does", event, Describe(question, old, book));
            if (old != book && _new.mutant == Mutant::None)
                Name(question, strengths);
        }
    }

    // The rules whose switch changes the answer
    void Name(Question const& question, Strengths const& strengths)
    {
        ++_totals.differences;
        bool named = false;
        bool before = _references[0].Refuses(question, _now, strengths);
        for (std::size_t rule = 0; rule < RULES; ++rule)
        {
            bool const after = _references[rule + 1].Refuses(question, _now, strengths);
            if (after != before)
            {
                ++_totals.byRule[rule];
                named = named || rule < CLASSES;
            }
            before = after;
        }
        _totals.unnamedOnly += !named;
    }

    // The invariant, from the state the events left: every offered order ends at once on the spot
    void CheckLoop()
    {
        bool const party = _random.OneIn(2);
        bool const clockRuns = _random.OneIn(2);
        Strengths strengths;
        // Holds every fight the events judged, and none that the offers judge
        strengths.lone = strengths.party = {4000, 0, _now.level, 1};
        std::vector<FB::Failure> offers;
        std::uint32_t const count = 1 + _random.Below(LOOP_OFFERS);
        for (std::uint32_t id = 1; id <= count; ++id)
        {
            FB::Failure offer;
            offer.level = _now.level;
            offer.quests = {1 + id % FIELD_QUESTS};
            switch (_random.Below(8))
            {
                case 0:
                    offer.subject = FB::OrderSubject(id, 0);  // a service's creature
                    offer.cause = Cause::OrderInPlace;
                    break;
                case 1:
                    offer.subject = FB::OrderSubject(0, id);  // the group's stop
                    offer.cause = Cause::OrderInPlace;
                    break;
                case 2:
                    offer.subject = {SubjectKind::Goal, KeyOf(id)};
                    offer.cause = Cause::GoalStalled;
                    break;
                case 3:
                    offer.subject = {SubjectKind::Errand, id};
                    offer.cause = Cause::ErrandFailed;
                    break;
                case 4:
                    offer.subject = {SubjectKind::Node, id};
                    offer.cause = Cause::Dry;
                    break;
                case 5:
                    offer.subject = {SubjectKind::Quest, id};
                    offer.cause = Cause::GivesNothing;
                    break;
                case 6:
                    offer.subject = {SubjectKind::Node, id};
                    offer.cause = Cause::NotReached;
                    break;
                default:
                    offer.subject = {SubjectKind::Node, id};
                    offer.cause = Cause::Danger;
                    if (party || _random.OneIn(2))
                        offer.fight = {5000, _now.level};
                    break;
            }
            offers.push_back(offer);
        }
        FB::Asker const asker{_now.level, FB::Question::Work, party, strengths.party};
        NewSide side = _new;
        Now now = _now;
        std::uint32_t ends = 0;
        while (ends <= count)
        {
            auto const offered = std::find_if(offers.begin(), offers.end(), [&](FB::Failure const& offer)
                                              { return !FB::RefusedBy(side.book, offer.subject, asker, now.ms); });
            if (offered == offers.end())
                return;
            side.Add(*offered, now);
            ++ends;
            now.ms += clockRuns ? SECOND : 0;
        }
        ++_totals.loops;
    }
};

// Odd, and every step is whole seconds: the old lists never see their "no time" 0. The second start lets the runs cross
// 2^32 ms, where the old clocks wrap
constexpr std::array<std::uint64_t, 2> STARTS{(1ULL << 30) + 1, (1ULL << 32) - 200 * MINUTE + 1};

Totals PlayAll(std::uint32_t seeds, Mutant mutant)
{
    constexpr std::uint32_t EVENTS = 250;
    Totals totals;
    for (std::uint64_t const start : STARTS)
        for (std::uint32_t seed = 1; seed <= seeds; ++seed)
            Run(seed, start, mutant, totals).Play(EVENTS);
    return totals;
}
}  // namespace

int main()
{
    constexpr std::uint32_t SEEDS = 160;
    constexpr std::uint32_t MUTANT_SEEDS = 40;
    constexpr std::uint64_t EXERCISED = 100;  // a rule met less often is not tested
    Counts counts;
    Totals const totals = PlayAll(SEEDS, Mutant::None);
    std::printf("%llu questions, %llu differences, %llu of them by CN.59 or CN.63 alone\n",
                static_cast<unsigned long long>(totals.questions), static_cast<unsigned long long>(totals.differences),
                static_cast<unsigned long long>(totals.unnamedOnly));
    counts.Check(totals.oldWrong == 0, "the rules in their old form are the old lists: " +
                                           std::to_string(totals.oldWrong) + " answers no rule names");
    counts.Check(totals.bookWrong == 0, "the rules in their new form are the book: " +
                                            std::to_string(totals.bookWrong) + " answers no rule names");
    counts.Check(totals.loops == 0, "no loop: " + std::to_string(totals.loops) + " states with an endless order");
    for (std::size_t rule = 0; rule < RULES; ++rule)
    {
        std::printf("  %-26s %llu\n", RULE_NAMES[rule], static_cast<unsigned long long>(totals.byRule[rule]));
        counts.Check(totals.byRule[rule] >= EXERCISED, std::string(RULE_NAMES[rule]) + " is exercised");
    }
    for (std::size_t mutant = 1; mutant < static_cast<std::size_t>(Mutant::Count); ++mutant)
    {
        Totals const mutated = PlayAll(MUTANT_SEEDS, static_cast<Mutant>(mutant));
        bool const loops = static_cast<Mutant>(mutant) == Mutant::NoKeyWithoutNode ||
                           static_cast<Mutant>(mutant) == Mutant::UnjudgedUnwritten;
        std::uint64_t const caught = loops ? mutated.loops : mutated.bookWrong;
        counts.Check(caught > 0, std::string("mutant caught: ") + MUTANT_NAMES[mutant]);
        std::printf("  mutant %-34s %llu\n", MUTANT_NAMES[mutant], static_cast<unsigned long long>(caught));
    }
    std::printf("failure compare selftest: %d passed, %d failed\n", counts.passed, counts.failed);
    return counts.failed ? 1 : 0;
}
