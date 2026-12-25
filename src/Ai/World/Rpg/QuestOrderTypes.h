/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTORDERTYPES_H
#define _PLAYERBOT_QUESTORDERTYPES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

// The order a quest route gives a bot (questing plan WQ17c, PLAN 3.10 part 4, WQ.40 and WQ.43): a place, the needs
// the plan expects there, an allowance in yards for the way, and an end. The executor works every open need of the
// bot's log it finds at the place or within the allowance on the way; the expected needs only decide when the order
// is done. Its word and its place are its identity (SameOrder; a failed order is remembered by its node). The
// planner fills it (NodeRoute.h), the executor and the tests read it. No game header and no other planner header:
// NewRpgInfo.h includes this file
namespace Planner
{
namespace QuestLog
{
struct Record;  // QuestLogRules.h: a bot's failure record as the accept and the log upkeep read it
}

constexpr std::uint32_t ORDER_HAND_IN = 0xFFFFFFFFu;  // QuestOrderNeed::objective of a hand-in (QuestFields::HAND_IN)
constexpr std::uint32_t ORDER_TAKE = 0xFFFFFFFEu;     // and of a quest taken at its giver (QuestFields::TAKE)

// The 100 yd square of a point and its key: what an order's `cell` and its rows hold
constexpr float FIELD_CELL_YARDS = 100.0f;
constexpr std::int32_t FIELD_CELL_BITS = 24;
constexpr std::uint64_t FIELD_CELL_MASK = (std::uint64_t{1} << FIELD_CELL_BITS) - 1;
constexpr std::uint64_t FIELD_MAP_MASK = 0xFFFF;

// The square's index of one coordinate; floor, so 100.0 is square 1 and -0.01 is square -1
inline std::int32_t FieldCellOf(float coordinate)
{
    return static_cast<std::int32_t>(std::floor(coordinate / FIELD_CELL_YARDS));
}

// Map and the two signed square indices in 64 bits (16 + 24 + 24)
inline std::uint64_t FieldCellKey(std::uint32_t mapId, std::int32_t cellX, std::int32_t cellY)
{
    return ((static_cast<std::uint64_t>(mapId) & FIELD_MAP_MASK) << (2 * FIELD_CELL_BITS)) |
           ((static_cast<std::uint64_t>(static_cast<std::uint32_t>(cellX)) & FIELD_CELL_MASK) << FIELD_CELL_BITS) |
           (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cellY)) & FIELD_CELL_MASK);
}

inline std::uint64_t FieldCellKeyAt(std::uint32_t mapId, float x, float y)
{
    return FieldCellKey(mapId, FieldCellOf(x), FieldCellOf(y));
}

inline std::uint32_t FieldMapOf(std::uint64_t key) { return static_cast<std::uint32_t>(key >> (2 * FIELD_CELL_BITS)); }

inline std::int32_t FieldSignExtend(std::uint64_t bits)
{
    constexpr std::uint64_t SIGN = std::uint64_t{1} << (FIELD_CELL_BITS - 1);
    return static_cast<std::int32_t>(static_cast<std::int64_t>((bits ^ SIGN)) - static_cast<std::int64_t>(SIGN));
}

inline std::int32_t FieldCellXOf(std::uint64_t key)
{
    return FieldSignExtend((key >> FIELD_CELL_BITS) & FIELD_CELL_MASK);
}

inline std::int32_t FieldCellYOf(std::uint64_t key) { return FieldSignExtend(key & FIELD_CELL_MASK); }

// What the plan expects at the place, as the log's word
enum class QuestOrderWord : std::uint8_t
{
    Field = 0,   // credits of objectives, with whatever is handed in or taken there
    HandIn = 1,  // only hand-ins and takes at their NPCs
    Way = 2      // a way to walk: nothing expected but the arrival
};

// How an order ends. A plan sets Done or Arrived: what ends the order before its minutes pass. The executor names
// the end it found with any of them
enum class QuestOrderEnd : std::uint8_t
{
    Done = 0,      // the expected needs are done
    Arrived = 1,   // the bot is at the place (a way)
    Time = 2,      // the minutes passed
    Dry = 3,       // the place gave nothing
    Replaced = 4,  // a newer route gave another order
    NoEnder = 5,   // WQ19b: at the place the look time passed with an expected hand-in not handed in (its failure row)
    Bags = 6,      // WQ18b: as no_ender, but every such hand-in is one the bags refuse: no failure row, the quest stays
    Danger = 7,    // questing-2 QS16a: as dry, but each target the place showed since its quiet began, awareness left
    Stall = 8,     // questing-4 QU35: the stall net, no progress for STALL_MINUTES (dry there, unreached before it)
    EnderAway = 9  // planner PT5: as no_ender, no living ender at its spawn (respawn pending): no row, held
};

// Groups-guilds WS18f (WS.65, WS.66; plan 3.12 point 7): what a questing group's stop is: quest work, a service stop
// (word Way, node 0: each member's errands at its place, QuestOrder::services) or the far stop (a far route's first
// order, the group's move). A lone route's orders are all Quest
enum class QuestStopKind : std::uint8_t
{
    Quest = 0,
    Service = 1,
    Far = 2
};

// Questing-2 QS16a: awareness's judgement of a candidate target the bot would fight (Awareness::JudgeTarget, the
// executor's NewRpgDoQuestAction::Judge). Unasked: not asked (an object, a friendly creature, or one no pick reached),
// which a pick may take
enum class TargetJudgement : std::uint8_t
{
    Unasked = 0,
    Take = 1,
    Left = 2,     // strong or many: the bot starts no such fight; on an order it counts (QuestOrderRun::refused)
    Unknown = 3,  // the bot's picture does not hold it: skipped for now, never counted as left
    Asked = 4,    // too many as they stand, and awareness still looks for a pull (AV.53): as Unknown, ask again
    Pull = 5      // too many as they stand, but it can be drawn out of its group: taken when no other can be
};

constexpr char const* QuestOrderWordName(QuestOrderWord word)
{
    switch (word)
    {
        case QuestOrderWord::HandIn:
            return "hand_in";
        case QuestOrderWord::Way:
            return "way";
        default:
            return "field";
    }
}

constexpr char const* QuestOrderEndName(QuestOrderEnd end)
{
    switch (end)
    {
        case QuestOrderEnd::Arrived:
            return "arrived";
        case QuestOrderEnd::Time:
            return "time";
        case QuestOrderEnd::Dry:
            return "dry";
        case QuestOrderEnd::Replaced:
            return "replaced";
        case QuestOrderEnd::NoEnder:
            return "no_ender";
        case QuestOrderEnd::Bags:
            return "bags";
        case QuestOrderEnd::Danger:
            return "danger";
        case QuestOrderEnd::Stall:
            return "stall_net";
        case QuestOrderEnd::EnderAway:
            return "ender_away";
        default:
            return "done";
    }
}

// One need the plan expects at the place: the quest and its objective (QuestExec::ObjectiveAt's index), or the
// hand-in or take mark
struct QuestOrderNeed
{
    std::uint32_t quest{0};
    std::uint32_t objective{ORDER_HAND_IN};
    std::uint32_t credits{0};  // the credits the plan took off the need for this stop; 0: less than one expected
    // Groups-guilds WS2a: the members of a group's plan whose need it is (QuestFields::Need::members); 0: the bot's
    std::uint8_t members{0};

    bool operator==(QuestOrderNeed const& other) const { return quest == other.quest && objective == other.objective; }
};

struct QuestOrder
{
    QuestOrderWord word{QuestOrderWord::Field};
    QuestOrderEnd end{QuestOrderEnd::Done};
    std::uint32_t mapId{0};
    float x{0.0f};  // the place: its node's point, or a way's or test order's point
    float y{0.0f};
    std::uint64_t cell{0};                 // the key of the place's square (FieldCellKeyAt): rows, SameOrder
    std::vector<QuestOrderNeed> expected;  // hand-ins first
    float allowanceYards{0.0f};            // how far off the way and the place the bot works what it finds
    float walkMinutes{0.0f};               // the plan's walk to the place from where the order before it ends
    float minutes{0.0f};                   // the stay: the order ends when it has been at the place this long
    // The stay as the plan prices it (questing-3 QT28): the time until its last expected credit, at most `minutes`;
    // 0: an order no route priced
    float pricedMinutes{0.0f};
    float worthPerMinute{0.0f};  // what the plan expects of the priced stay
    std::uint32_t node{0};  // questing-2 QS24b: the travel graph node of the place (playerbots_travelnode.id); 0: none
    float z{0.0f};          // the node point's height
    // Questing-4 QU23b: the crowd the plan priced at the node, for the order's `quest_field node` row: the other bots
    // ordered there and the spawns of the kinds the stop needs (NodeRoute::Offer)
    std::uint32_t crowdBots{0};
    std::uint32_t spawns{0};
    // Groups-guilds WS16d-3 (WS.42): a group member's stop whose fight needs the shared plan lists only for the party
    // (GroupRoute::MemberRoute::party). Every stop of the group is worked around its one spot (WS17f, WS.49:
    // QuestFieldExec::SpotAnswer); at a party stop a fight waits for the members there (WS.50)
    bool party{false};
    QuestStopKind stop{QuestStopKind::Quest};  // groups-guilds WS18f
    // WS18f: a service stop's errands, a bit per WorldTravel::ErrandKind (Goals::ErrandBit): the group's order the
    // members' union, a member's its own; 0 in a member's order: it waits there
    std::uint16_t services{0};
    // WS18g: a service stop's creature entry (the vendor or trainer each member's errand order names); 0 elsewhere
    std::uint32_t serviceEntry{0};
    // CN.71: a service stop that serves a member's due sale or repair: the group leaves its stop for it. A lesson visit
    // is not urgent
    bool urgent{false};
};

// Planner-2 PT4 (PT.1): a ready quest's hand-in as a far move prices it before its trip (NodeRoute::Detail::
// FarHandIns): taken, a stop before the trip, or left in the log because it costs more than it pays. Its worth, the
// minutes its stop adds to the move (the walk there and on to the far place less the walk straight there, plus the
// visit) and the ender's node; `unpriced`: the bound on the searches left its ender unsearched, so the minutes are
// only the least the stop could add
struct FarHandIn
{
    std::uint32_t quest{0};
    std::uint32_t node{0};
    float worth{0.0f};
    float minutes{0.0f};
    bool taken{false};
    bool unpriced{false};
};

// Whether a refreshed route's order is the running one: the same word and the same place, which is the node when
// either order names one (questing-2 QS24c) and the square of the place when neither does (way orders, test orders at
// a point)
inline bool SameOrder(QuestOrder const& a, QuestOrder const& b)
{
    return a.word == b.word && (a.node || b.node ? a.node == b.node : a.cell == b.cell);
}

// A node the bot saw empty (questing-3 QT28, QT.12): none of its spawns stood, so many seconds before the route begins
struct EmptiedNode
{
    std::uint32_t node{0};
    float seconds{0.0f};

    bool operator==(EmptiedNode const& other) const = default;
};

// A node other bots are ordered to (questing-4 QU23a, QU.37): the bot shares its field's supply with them
// (NodeRoute::CrowdShare). Players are not counted: they have no order
struct NodeCrowd
{
    std::uint32_t node{0};
    std::uint32_t bots{0};  // the other bots ordered to the node

    bool operator==(NodeCrowd const& other) const = default;
};

// Groups-guilds WS16b (WS.40): a node where awareness left a fight while an order worked it: the lowest fight strength
// it left there, in awareness's thousandths (1000: one ordinary creature of the level judged at), and that level
struct DangerNode
{
    std::uint32_t node{0};
    std::uint32_t strength{0};
    std::uint8_t level{0};

    bool operator==(DangerNode const& other) const = default;
};

// The nodes the bot's failed orders keep it from (questing-3 QT25, QT.11; FailureBook.h), each list sorted: a dry
// node gives no field work, so a hand-in or a take there stays a stop; a shut node (not reached) gives nothing; a
// `lone` node (danger nobody judged, CN.40) is dry for a bot in no party and open to a party.
// No node beside them is touched. The nodes it saw empty (QT30, sorted by node) keep it from nothing: the route
// prices them by what has respawned since (NodeRoute::Ask::emptiedNodes). WS16b (WS.40): the danger entries, one per
// node and sorted by node, give their fight needs only to a side that holds against them (NodeRoute::Ask::dangerNodes)
struct NodeMemory
{
    std::vector<std::uint32_t> dry;
    std::vector<std::uint32_t> shut;
    std::vector<EmptiedNode> emptied;
    std::vector<DangerNode> danger;
    std::vector<std::uint32_t> lone{};
    std::vector<std::uint64_t> places{};  // failed orders without a node (GoalApply::PlaceSubject), sorted

    bool operator==(NodeMemory const& other) const = default;
};

// The dry nodes of a bot in no party, sorted
inline std::vector<std::uint32_t> DryAlone(NodeMemory const& memory)
{
    std::vector<std::uint32_t> dry = memory.dry;
    dry.insert(dry.end(), memory.lone.begin(), memory.lone.end());
    std::sort(dry.begin(), dry.end());
    dry.erase(std::unique(dry.begin(), dry.end()), dry.end());
    return dry;
}

// Questing-3 QT36b, QT37 (QT.25): the stop the bot is walking to, word and node (node 0: none): the running order while
// its executor has not arrived and is not working (GoalApply::UnderWayOf). The route puts it after work at hand in the
// tie's order (NodeRoute::TieKey)
struct UnderWay
{
    QuestOrderWord word{QuestOrderWord::Field};
    std::uint32_t node{0};

    bool operator==(UnderWay const& other) const = default;
};

// The last use of an objective whose use brings something forth (WT35g, QuestExec::AwaitsBroughtForth): the wait for
// what comes runs from it and from each later engagement for the same objective, never from another need's work
struct ChainUse
{
    std::uint32_t quest{0};
    std::uint32_t objective{0};
    std::uint32_t at{0};  // getMSTime, 0: no use yet

    constexpr bool Of(std::uint32_t ofQuest, std::uint32_t ofObjective) const
    {
        return at && quest == ofQuest && objective == ofObjective;
    }
    constexpr void Engaged(std::uint32_t ofQuest, std::uint32_t ofObjective, std::uint32_t now)
    {
        if (Of(ofQuest, ofObjective))
            at = now;
    }
};

// WQ19a: one open need of the bot's log as the executor counted it (QuestFields::Need): the quest, the objective
// (QuestExec::ObjectiveAt's index, or the hand-in or take mark) and the credits left
struct QuestOrderOpen
{
    std::uint32_t quest{0};
    std::uint32_t objective{ORDER_HAND_IN};
    std::uint32_t left{0};
    std::uint8_t refusals{0};  // WQ33: refused stand points or walks at its targets (QuestFieldExec::StandRefused)
    // Groups-guilds WS13b: another member's need the bot helps with (QuestFieldExec::OpenHelps): not in its log, so
    // its one credit left is never counted down
    bool help{false};
    // Questing-coverage WQC20: the last ask of the item that brings it, and the cooldown left then
    std::uint32_t askedAt{0};
    std::uint32_t waitMs{0};
};

// WQ19a: one entry the executor's look seeks for an open need; one look per kind (creatures, objects) covers the
// entries of every open need
struct QuestOrderSeek
{
    std::uint32_t entry{0};
    std::uint32_t need{0};  // into QuestOrderRun::open
    bool object{false};
};

// WQ19a: a quest's progress (the sum of its counts) when last counted, and the credits it gained over the order
struct QuestOrderMark
{
    std::uint32_t quest{0};
    std::uint32_t progress{0};
    std::uint32_t gained{0};
};

constexpr std::size_t ORDER_CREDIT_STAMPS = 16;  // WQ23: the last credits' times kept for the rate

// WQ19a: the executor's state of a running order (NewRpgInfo::DoQuest::order; QuestFieldExec.h reads it). Times are
// the game's millisecond stamps (getMSTime: they wrap, compared as differences), 0 = not yet. The fields of batches F2
// and F3 are all here, so that NewRpgInfo.h is not touched again; a field a later step fills names it and stays zero
// until then
// Questing-3 QT13: what plans did with an order, bits of its QuestOrder row (QuestFieldExec::RowAmount): a plan kept
// it as its route's first stop; a plan kept it as a working field order while another first stop waited (QT29); its
// end `replaced` came from a newer route, at the executor's own end or a switch before it (without it, another status
// took the bot from an order no plan had replaced)
constexpr std::uint8_t ORDER_KEPT_FIRST = 1;
constexpr std::uint8_t ORDER_KEPT_WORKING = 2;
constexpr std::uint8_t ORDER_ROUTE_REPLACED = 4;

// Consolidation-4 CN25b: why an order ended short of its own end, for its QuestOrder row alone (no rule reads it). A
// newer plan replaced it (1-7), its group's stop gives way to a visit or is over (8, 9) or another status took the bot
// (10, 11). QuestGone, Provisional and Broke are in old logs only: a newer plan ends no order for a quest it leaves
// out, nor because the order began while it was made, and a need only takes the bot away (CN.70, CN.72, CN.73)
enum class QuestOrderWhy : std::uint8_t
{
    None = 0,
    SeenEmpty = 1,
    Died = 2,
    Stalled = 3,
    NothingLeft = 4,
    QuestGone = 5,
    Provisional = 6,
    Broke = 7,
    Visit = 8,
    StopMoved = 9,
    Switch = 10,
    WalkFailed = 11
};

// Why an order at its place waits, by its own act: for the empty node's respawn, for its group (the group's spot, a
// busy mate) or back from another player's target. A quiet look round is none of them
enum class OrderWaitKind : std::uint8_t
{
    None = 0,
    Respawn = 1,
    Group = 2,
    StandBack = 3
};

// An order's wait
struct OrderWait
{
    OrderWaitKind kind{};  // the last wait begun; one of a kind renewed with no find between goes on (since)
    std::uint32_t since{0};
    // The last tick of a wait for the group or back from a target: the quiet, the emptiness and the sit read it beside
    // QuestOrderRun::lastFound (QuestFieldExec::LastSign). A wait for the respawn is the quiet itself and never sets it
    std::uint32_t at{0};
    // Questing-3 QT30: the wait at the empty node the planner paid for: its start and its priced length
    // (QuestFieldExec::BeginPaidWait)
    std::uint32_t paidSince{0};
    std::uint32_t paidMs{0};
    // Questing-2 QS7a: the quiet wait sat out (QuestFieldExec::SitsDown): seated by the wait, since when and the quiet
    // it sat down in (QuietSince)
    bool sitting{false};
    std::uint32_t satAt{0};
    std::uint32_t satQuiet{0};
    std::uint32_t waitedAt{0};  // questing-coverage WQC17: the executor last came to the wait
};

struct QuestOrderRun
{
    QuestOrder order;
    std::uint32_t startedAt{0};
    std::uint32_t arrivedAt{0};         // the bot came within the arrival yards of its aim (QuestFieldExec::ArrivesNow)
    std::uint32_t lastFound{0};         // a target, a credit, a quest taken or handed in: the dry clock restarts
    std::uint32_t lastCount{0};         // the open needs were counted: the start and after each credit
    std::uint32_t closerAt{0};          // WQ43: before the arrival, the bot came nearer its aim than ever before
    float bestYards{0.0f};              // and that distance (QuestFieldExec::NoteCloser); a new aim forgets both
    bool replaced{false};               // a newer order asks for the bot: the next tick ends this one
    QuestOrderWhy why{};                // CN25b: why the newer order does, for the row
    std::uint8_t plans{0};              // QT13: ORDER_KEPT_FIRST, ORDER_KEPT_WORKING as plans kept it (MarkOrderKept)
    std::vector<QuestOrderOpen> open;   // the log's open needs at the last count
    std::uint32_t fetchMark{0};         // those needs' fetches then (FetchMark)
    std::vector<QuestOrderSeek> seeks;  // what the looks seek, for those needs
    std::vector<QuestOrderMark> marks;  // per quest of the log: the credits are the rises of its progress
    std::uint32_t placeCredits{0};      // credits after the arrival
    std::uint32_t wayCredits{0};        // WQ20: credits before it, within the allowance on the way
    std::uint16_t handIns{0};           // WQ19b: quests handed in on the order
    std::uint16_t takes{0};             // WQ31: quests taken on the order
    std::uint16_t refused{0};           // QS16a: judgements that left a candidate (TargetJudgement::Left)
    std::uint32_t lastLeft{0};          // and the last one's time: one since the quiet began makes the end danger
    std::uint32_t lastLook{0};          // WQ22: the far look's last time and counts
    std::uint16_t lookAlive{0};
    std::uint16_t lookTapped{0};
    std::uint16_t lookObjects{0};
    std::uint16_t lookPlayers{0};
    std::array<std::uint32_t, ORDER_CREDIT_STAMPS> creditAt{};  // WQ23: the last credits' times, a ring
    std::uint8_t creditNext{0};
    // AU3d (AU.12): the walk's acting clock. pausedMs is the time before the arrival the bot could not walk (a fight,
    // a recovery or rest to full, QuestFieldExec::NoteActing); the walk bound counts the wall time since a stamp less
    // the pause since it: the pause at lastCount (the start's is 0) and at closerAt; the executor's last tick and the
    // bot's rest clock as read then
    std::uint32_t pausedMs{0};
    std::uint32_t pausedAtCount{0};
    std::uint32_t pausedAtCloser{0};
    std::uint32_t tickAt{0};
    std::uint32_t restedAt{0};
    // WQ18b: the bot's failure record as the order last read it, with the record's version then (QuestFail::Reread):
    // read again only after a write, so the executor's tick copies no rows and takes no lock
    std::shared_ptr<QuestLog::Record const> fails;
    OrderWait wait;
    std::uint32_t stoodAt{0};  // QS7a: the wait's sit was last ended by something else (QuestFieldExec::StoodUp)
    std::uint64_t failsVersion{0};
    // Questing-2 QS25a: the current aim's arrival distance (QuestFieldExec::ArriveYards; 0: at the aim) and whether
    // it is an NPC (both set by AimOrder), and when the bot first stood at a node's point (QuestFieldExec::PointNow)
    float arriveYards{0.0f};
    bool aimNpc{false};
    std::uint32_t pointAt{0};
    // Questing-3 QT29: the last held target off the order's place whose row was written (QuestFieldExec::OffPlace)
    std::uint64_t offPlace{0};
    // Questing-3 QT30 (QT.12): when the order last reported its node as seen empty (QuestFieldExec::ReportEmpty; a
    // find or a wait of its own after it ends that emptiness, EmptyHolds)
    std::uint32_t emptyAt{0};
    // Planner-3 PV6 (PV.2): the time until the empty node's target respawns, within the paid wait's cap (0: none); a
    // wait begun for it lasts at least this long and outlasts the stay (QuestFieldExec::BeginPaidWait, End)
    std::uint32_t respawnMs{0};
    // Questing-4 QU55: the test constraint quickorder at the order's start (QuestFieldExec::QuickMs)
    bool quick{false};
    // Planner PN44 (PN.50): the wait's place among the sought entries' spawns (QuestFieldExec::DrawPlace), drawn once
    // arrived and again after each sit there (MovesOn), forgotten with the aim (NewAim): whether it was drawn, the
    // drawn spawn + 1 (0: none, the node's point is the place), the place, when the bot first stood at it (PlaceNow)
    // and the length of the sit there (SatDown)
    bool waitDrawn{false};
    std::uint32_t waitSpot{0};
    float waitX{0.0f};
    float waitY{0.0f};
    float waitZ{0.0f};
    // Awareness AV5b (AV.27): the drawn spawn's point, and the spawns whose walk found no way round in this order,
    // which no draw takes again
    std::array<float, 3> waitSpawn{};
    std::vector<std::array<float, 3>> passedSpots;
    std::uint32_t placeAt{0};
    std::uint32_t sitMs{0};
    // Groups-guilds WS16d-1 (WS.40): the lowest fight strength awareness left on the order, at the order's node and
    // the level judged at (QuestFieldExec::NoteLeft; strength 0: none), the node's danger entry from that judgement on
    // (WS16d-3: Planner::NoteDangerJudged, GoalApply::NoteDanger); and the strongest fight the bot began alone
    // (QuestFieldExec::NoteTaken), which a credit at the place makes a fight held there (Planner::NoteCreditAt)
    DangerNode left;
    DangerNode taken;
    // Groups-guilds WS20e (WS.83): awareness left a fight at the order's place (QuestFieldExec::NoteLeft), entry or
    // none: the order's danger end leaves the node to the danger memory (GoalApply::RemembersNode)
    bool judged{false};
    // Groups-guilds WS20e2: the order's party take wrote its row (`quest_exec party_take`, one an order)
    bool partyTaken{false};
    // Groups and guilds WS16d-2, WS18d: the last look of the sight trigger at a camp moment (getMSTime, 0: none)
    std::uint32_t campLookMs{0};
    // Groups and guilds WS19f (WS.74): the last sight look of a field order's scan (getMSTime, 0: none), its own stamp
    // so the camp asks and the SightSeconds look do not starve each other
    std::uint32_t sightLookMs{0};
    // Groups-guilds WS17f (WS.49): the group's spot as the last look at the group's held stop (spotNode) answered
    // (QuestFieldExec::SpotAnswer, 1 + its SpotWord; 0: no spot rule): during that look's picks a Take keeps the seek
    // within helpYards of the spot; until the next look a Walk goes to it and a Stay stands. spotBusyMs: the member's
    // busy mark on the board renewed last (getMSTime; 0: it took no target at a spot)
    std::uint8_t spotWord{0};
    std::uint32_t spotNode{0};
    float spotX{0.0f};
    float spotY{0.0f};
    std::uint32_t spotBusyMs{0};
};
}  // namespace Planner

#endif
