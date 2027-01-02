/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTFIELDEXEC_H
#define _PLAYERBOT_QUESTFIELDEXEC_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <numbers>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "BlockedWayRules.h"
#include "KillValues.h"
#include "NodeOffers.h"
#include "NodeTargets.h"
#include "QuestFields.h"
#include "QuestOrderTypes.h"
#include "StatusEndRules.h"
#include "StatusEndTypes.h"

// The executor on an order (questing plan WQ19a, PLAN 3.10 part 4, WQ.43 points 5 and 6): at the order's place the
// bot works every open need of its log that it finds, and the order ends by its own end. Pick chooses among the
// candidates the looks found (one look per kind covers every open need's entries), End names the end a tick finds.
// Questing-3 QT29 (QT.12): a field order's place is the way to targets, not their limit: once arrived it takes every
// target of an open need its looks find on its map, whichever node holds it (OnOrder). Every order and every wait
// still ends: the stay counts from the arrival whatever the bot finds (End: `time`), each target ends by the
// pursuit's and the stand's bounds, and with none in sight the bot walks back to the place, where the look time ends
// the order.
// One owner of the bot's next fight (QT29): at its place, to its end, a field order chooses it alone
// (ChoosesFights), so the executor ticks between two fights and every end above is reached.
// An order writes no failure row for a target that is not there: its ends map to outcomes other than Abandoned, but
// for no_ender (WQ19b: a ready quest it expected to hand in at the place, not handed in after the look time).
// Pure: the node targets (NodeView), the log's needs (QuestFields::Needs) and the order's state (QuestOrderRun); no
// game object.
// tests/quest-field-exec-selftest.cpp checks it over generated orders and logs
namespace Planner
{
namespace QuestFieldExec
{
// Quiet (QuietMs: no candidate and no credit) this long: dry. Since questing-3 QT30 it is the bound, not the rule: a
// node seen empty asks the planner at once (SeesEmpty)
constexpr std::uint32_t LOOK_MS = 60 * 1000;
// Questing-4 QU55: a field order under the test constraint quickorder waits a quarter as long (QuickMs)
constexpr std::uint32_t QUICK_DIVISOR = 4;
constexpr float WALK_SLACK = 2.0f;            // not at the place after this many times the planned walk plus the
                                              // stay: the order ends `time` (every order ends)
constexpr float MAX_MINUTES = 24.0f * 60.0f;  // a stay or walk longer than this counts as this long
constexpr std::uint32_t MS_PER_MINUTE = 60 * 1000;
constexpr std::uint32_t ROW_COUNT_MAX = 0xFFF;  // the QuestOrder row's credits and minutes, 12 bits each
constexpr std::uint64_t ROW_CELL_MASK = 0x3FF;  // and its cell, 10 bits a coordinate
constexpr float WAY_MINUTES = 5.0f;    // WQ20: a way's stay, the slack for the work on the way: a way that does not
                                       // arrive ends `time` after twice its walk plus this
constexpr float CLOSER_YARDS = 10.0f;  // WQ43: nearer the aim than ever by this much restarts the walk's bound

// What a look found for an open need: a creature or an object, where it stands; questing-2 QS16a: a creature's
// judgement by awareness, asked only of the one a pick would return (PickJudged); QS25b: its kind's entry and the
// worth of one kill or use of it to the bot (KillValues::Of)
struct Candidate
{
    std::uint32_t need{0};  // into QuestOrderRun::open
    FieldKind kind{FieldKind::Creature};
    std::uint64_t guid{0};  // a creature's (the executor's judge finds it by this); objects 0
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    TargetJudgement judged{TargetJudgement::Unasked};
    std::uint32_t spawn{0};  // questing-2 QS25a: its spawn's guid (AtPlace); 0: summoned
    std::uint32_t entry{0};
    float value{0.0f};
};

// The bot as Pick asks of it: where it stands; WQ20: whether it walks to the place (not arrived), when the way's
// allowance applies; questing-2 QS25b: its run speed, yards per second
struct PickAsk
{
    float x{0.0f};
    float y{0.0f};
    bool onWay{false};
    float runSpeed{QuestPlan::DEFAULT_RUN_SPEED};
};

// Questing-2 QS25a (QS.16, QS.20): what the rules ask of the node targets: the dataset (null: none built) and its
// reach in walked yards
struct NodeView
{
    NodeTargets const* targets{nullptr};
    float reachYards{0.0f};
};

constexpr float REACH_YARDS = 100.0f;  // QS.20: a node's reach; the reach without a dataset

inline NodeView ViewOf(NodeTargets const* targets)
{
    std::uint16_t const reach = targets ? targets->BuildRow().reachYards : 0;
    return {targets, reach ? static_cast<float>(reach) : REACH_YARDS};
}

// A game time as the run keeps it: 0 means "not yet", so a stamp taken at 0 is 1
inline std::uint32_t Stamp(std::uint32_t now) { return now ? now : 1; }

// WQ43 (L4): the bot's distance to its aim before the arrival, each executor tick (DoOrder). The first distance, and
// one at least CLOSER_YARDS below the best so far, becomes the best and restarts the walk's bound (End): a bot that
// still closes on its aim between its fights is not stuck. The best falls by a step at each restart and only a new aim
// (at a count of the log) forgets it, so a bot that never arrives restarts the bound a bounded number of times
inline void NoteCloser(QuestOrderRun& run, float yards, std::uint32_t now)
{
    if (run.arrivedAt || (run.closerAt && yards > run.bestYards - CLOSER_YARDS))
        return;
    run.bestYards = yards;
    run.closerAt = Stamp(now);
    run.pausedAtCloser = run.pausedMs;
}

// A count of the bot's quest log (CountOrder): its moment and the bound's pause then are one fact (AU3d: the walk since
// the last count leaves out the time paused before it)
inline void NoteCounted(QuestOrderRun& run, std::uint32_t now)
{
    run.lastCount = Stamp(now);
    run.pausedAtCount = run.pausedMs;
}

// The walk's acting clock, each executor tick before the arrival: the span since the last tick is not walking time as
// far as a fight (`fightedMs` of it, as the glue reads the fight's open and close) or a recovery or a rest to full
// (AU.26: `restedMs` is the bot's rest clock now, RestClock::PausedMs; its advance since the last tick) lay in it, and
// not at all while the order's own trip is held (`tripHeld`; pathing-2 PB16b: the trip has its own clocks, and the
// planned walk of an order on another map says nothing of it). A bot with none of them loses nothing: its bound is the
// wall clock's. After the arrival nothing counts
inline void NoteActing(QuestOrderRun& run, std::uint32_t now, std::uint32_t fightedMs, std::uint32_t restedMs,
                       bool tripHeld = false)
{
    if (run.arrivedAt)
    {
        run.tickAt = 0;
        return;
    }
    std::uint32_t const span = run.tickAt ? now - run.tickAt : 0;
    std::uint32_t const fought = std::min(fightedMs, span);
    std::uint32_t const rested = std::min(restedMs - run.restedAt, span - fought);
    run.pausedMs += tripHeld ? span : fought + rested;
    run.restedAt = restedMs;
    run.tickAt = Stamp(now);
}

// Questing-2 QS25a (QS.23): a field order at a node counts as arrived within the node's reach plus this of its point,
// so the stay starts there (the dry clock: QuietMs); every other aim (an NPC, a way's end, an order at no node) at the
// aim
constexpr float ARRIVE_BEYOND_REACH_YARDS = 50.0f;
constexpr float POINT_YARDS = 10.0f;  // at the aim itself: the bot walks to it and waits there
// Planner PN44 (PN.50): an arrived field order at a node waits at a place drawn among its sought entries' spawns
// (DrawPlace) instead of the node's point; the bot stands at it within this, in the plane, and the yards the steps
// below are given are then to it. Without one (no spawn of a sought entry at the node), the node's point
constexpr float PLACE_YARDS = 4.0f;

// The yards within which the bot stands at its wait's place: the drawn place's, else the aim's
inline float WaitYards(QuestOrderRun const& run) { return run.waitSpot ? PLACE_YARDS : POINT_YARDS; }

// Where an act at the order's place, at no target, is done: the nearest of the objective's areas within `reach` of the
// order's point. Questing-classic QC9 (q11169): an objective keeps its largest areas only, so a node of its foes may
// have none; an item set down before its foes are fought (QuestBring::first) is then used at the drawn place, which is
// at one of their spawns. None: nowhere at this order
inline std::optional<AreaPoint> BringSpot(QuestObjective const& objective, QuestOrderRun const& run, float reach)
{
    AreaPoint const* nearest = nullptr;
    float nearestYards = reach;
    for (AreaPoint const& area : objective.areas)
        if (float const yards = std::hypot(area.x - run.order.x, area.y - run.order.y);
            area.mapId == run.order.mapId && yards <= nearestYards)
        {
            nearest = &area;
            nearestYards = yards;
        }
    if (nearest)
        return *nearest;
    if (!objective.bring.first || !run.waitSpot)
        return std::nullopt;
    return AreaPoint{run.order.mapId, run.waitX, run.waitY, run.waitZ, 0.0f, 1};
}

inline float ArriveYards(QuestOrder const& order, NodeView const& view, bool aimNpc)
{
    if (order.word == QuestOrderWord::Field && order.node && !aimNpc)
        return view.reachYards + ARRIVE_BEYOND_REACH_YARDS;
    return POINT_YARDS;
}

// Whether the order's aim is a node's point, which the bot walks on to after its arrival (PointNow, pointAt)
inline bool HasPoint(QuestOrderRun const& run)
{
    return run.order.word == QuestOrderWord::Field && run.order.node && !run.aimNpc;
}

// Pathing-2 PB16a: the bot's yards to a place of its order; on another map than the order's (`onMap` false) the bot is
// far from every place of it, whatever the two maps' coordinates say
constexpr float OTHER_MAP_YARDS = 100000.0f;

constexpr float OrderYards(bool onMap, float yards) { return onMap ? yards : OTHER_MAP_YARDS; }

// Whether this tick arrives (yards: the bot's distance to its aim, in 3D)
inline bool ArrivesNow(QuestOrderRun const& run, float yards)
{
    return !run.arrivedAt && yards <= std::max(run.arriveYards, POINT_YARDS);
}

// A new aim is a new walk: its arrival, its distances, its point and its wait's place are taken anew
inline void NewAim(QuestOrderRun& run)
{
    run.arrivedAt = 0;
    run.pointAt = 0;
    run.closerAt = 0;
    run.bestYards = 0.0f;
    run.waitDrawn = false;
    run.waitSpot = 0;
    run.placeAt = 0;
}

// Whether this tick first finds the bot at its node's point (the trace point_reached), once per aim. PN44: with a
// drawn place (yards to it), at that place: the first stand among the spawns
inline bool PointNow(QuestOrderRun const& run, float yards)
{
    return run.arrivedAt && !run.pointAt && HasPoint(run) && yards <= WaitYards(run);
}

// PN44: whether this tick first finds the bot at its present drawn place (each place once; yards to it)
inline bool PlaceNow(QuestOrderRun const& run, float yards)
{
    return run.arrivedAt && run.waitSpot && !run.placeAt && yards <= PLACE_YARDS;
}

// QS25a (QS.23): one rule for the aim, arrived or not: a target the order takes in sight first; none, to the aim (a
// node's point, an NPC, a way's end) while farther than POINT_YARDS; there the bot waits and sits out the quiet.
// PN44: the aim of an arrived field order at a node is its drawn place, stood at within atYards (WaitYards)
enum class OrderStep : std::uint8_t
{
    Target,
    ToAim,
    Wait
};

inline OrderStep StepOf(bool target, float yards, float atYards = POINT_YARDS)
{
    if (target)
        return OrderStep::Target;
    return yards > atYards ? OrderStep::ToAim : OrderStep::Wait;
}

// QS25a: the walk's bound at the start: the plan's walk when the order brings one (a route order: its search's
// seconds), else the straight walk at run speed (a test order)
inline float StartWalkMinutes(float planned, float straight) { return planned > 0.0f ? planned : straight; }

// Whether the order counts the log again (the executor's tick, NoteOrderCredits): a quest it works turned complete or
// left the log (worked(quest): its status is neither incomplete nor failed; a failed one keeps its objectives open, so
// it is not counted each tick). A take's need closes at the counts the takes start. WQ43 (L2): an open hand-in whose
// quest left the log without its reward (gone(quest)) counts again too, so its stale need closes: the quest is in no
// NoEnderQuests and the order gives up no quest the bot no longer holds
template <typename Worked, typename Gone>
bool CountAgain(std::span<QuestOrderOpen const> open, Worked const& worked, Gone const& gone)
{
    return std::any_of(open.begin(), open.end(),
                       [&](QuestOrderOpen const& need)
                       {
                           if (need.objective == QuestFields::TAKE || need.help)  // WS13b: no quest of the log
                               return false;
                           if (need.objective == QuestFields::HAND_IN)
                               return need.left > 0 && gone(need.quest);
                           return worked(need.quest);
                       });
}

// Questing-3 QT29 (QT.15): the quests the order worked at its last count (an objective open: no hand-in, no take) that
// are ready now (ready(quest): complete, or handed in), each once, ascending. NoteOrderCredits asks before it counts
// the log again and that count drops a ready quest's objectives, so a quest is named at one tick only: its QuestReady
// row and the plan asked for it come once
template <typename Ready>
std::vector<std::uint32_t> TurnedReady(std::span<QuestOrderOpen const> open, Ready const& ready)
{
    std::vector<std::uint32_t> quests;
    for (QuestOrderOpen const& need : open)
        if (need.objective != QuestFields::HAND_IN && need.objective != QuestFields::TAKE && !need.help &&
            ready(need.quest))
            quests.push_back(need.quest);
    std::sort(quests.begin(), quests.end());
    quests.erase(std::unique(quests.begin(), quests.end()), quests.end());
    return quests;
}

// Questing-4 QU55: a quest the order expects to hand in that is ready (ready(quest): complete) but was never named
// (counted(quest): its QuestReady row was written, PlayerbotAI::RecordQuestCompleted), each once, ascending. A quest
// that turned ready between two orders was worked by neither order's count (TurnedReady), so the order that starts
// to hand it in writes its row
template <typename Ready, typename Counted>
std::vector<std::uint32_t> ReadyUnnamed(QuestOrder const& order, Ready const& ready, Counted const& counted)
{
    std::vector<std::uint32_t> quests;
    for (QuestOrderNeed const& need : order.expected)
        if (need.objective == QuestFields::HAND_IN && ready(need.quest) && !counted(need.quest))
            quests.push_back(need.quest);
    std::sort(quests.begin(), quests.end());
    quests.erase(std::unique(quests.begin(), quests.end()), quests.end());
    return quests;
}

inline std::uint32_t MinutesMs(float minutes)
{
    return static_cast<std::uint32_t>(std::clamp(minutes, 0.0f, MAX_MINUTES) * static_cast<float>(MS_PER_MINUTE));
}

// Questing-4 QU55: a field order's wait under the test constraint quickorder (run.quick): a QUICK_DIVISOR-th of it;
// an order at NPCs and a way keep theirs
inline std::uint32_t QuickMs(QuestOrderRun const& run, std::uint32_t ms)
{
    return run.quick && run.order.word == QuestOrderWord::Field ? ms / QUICK_DIVISOR : ms;
}

// Questing-2 QS16a (DP.23: danger is awareness's): a candidate awareness left or does not see is not taken; one not
// asked yet may be. The level rule that stood here went with it
constexpr bool MayTake(TargetJudgement judged)
{
    return judged == TargetJudgement::Unasked || judged == TargetJudgement::Take;
}

// An answer on an order: a left one counts and stamps the run (End: danger), any other is none (true: it counted)
inline bool NoteJudged(QuestOrderRun& run, TargetJudgement judged, std::uint32_t now)
{
    if (judged != TargetJudgement::Left)
        return false;
    if (run.refused < 0xFFFF)
        ++run.refused;
    run.lastLeft = Stamp(now);
    return true;
}

// Groups-guilds WS16d-1, WS16d-3 (WS.40, PLAN 3.10 point 1): a fight awareness left on the order, of `strength`
// (awareness's thousandths; 0: not given) judged at `level`: the lowest at that level is the order's danger entry
// (run.left; a level since then replaces it), which the judgement writes to the node's memory at once
// (Planner::NoteDangerJudged). WS20e (WS.83): only a fight the route's rule refuses for the bot unhurt and not careful
// (`unhurt`: the bot alone at full health, EliteQuest::FightStrength; NodeRoute::Refuses, the route's own read) is
// one; a fight left hurt or careful that the bot holds unhurt writes nothing. Each call is a judgement at the order's
// place (run.judged). True: the entry changed and is written; an equal or stronger fight writes nothing
inline bool NoteLeft(QuestOrderRun& run, std::uint32_t strength, std::uint8_t level, EliteQuest::Party const& unhurt)
{
    run.judged = true;
    DangerNode const fight{run.order.node, strength, level};
    if (!strength || !NodeRoute::Refuses(unhurt, fight) ||
        (run.left.strength && run.left.level == level && strength >= run.left.strength))
        return false;
    run.left = fight;
    return true;
}

// Awareness-7 AZ13: the most kinds of creatures an order remembers its walks were given up at
constexpr std::size_t SHUT_KINDS_MAX = 8;

// Awareness-7 AZ13 (AZ.6): a walk of the order was given up at a creature of this entry (0: none is known)
inline void NoteShutBy(QuestOrderRun& run, std::uint32_t creature)
{
    if (creature && run.shutBy.size() < SHUT_KINDS_MAX &&
        std::find(run.shutBy.begin(), run.shutBy.end(), creature) == run.shutBy.end())
        run.shutBy.push_back(creature);
}

// Groups-guilds WS16d-1 (WS.40): a fight the bot begins alone on the order, of `strength` judged at `level`: the
// strongest is kept (a level since then replaces it), and a credit at the place makes it a fight held there
inline void NoteTaken(QuestOrderRun& run, std::uint32_t strength, std::uint8_t level)
{
    if (strength && (run.taken.level != level || strength > run.taken.strength))
        run.taken = {run.order.node, strength, level};
}

// Questing-2 QS7a (the user, 2026-11-28: to tell waiting from being stuck): an arrived order's quiet wait is sat out.
// The quiet runs from the arrival, the first stand at a node's point (QS25a: the bot sits only there) or the last
// sign (LastSign), the latest of them; the bot sits once SIT_AFTER_MS of it passed, still and standing, once per
// quiet, so a look that finds the next target at once leaves it standing. Its ways out (a target, the
// order's end, a giver) stand it up and spend the quiet; a stand by something else (a cast, a hit) lets it sit again
// SIT_AFTER_MS later
constexpr std::uint32_t SIT_AFTER_MS = 5 * 1000;

// Questing-coverage WQC17: a bot that waits at its order's place is on foot (a mounted one never sits, so never moves
// on). It ages out, so a bot that walks on may mount again
inline bool KeepsOnFoot(QuestOrderRun const& run, std::uint32_t now)
{
    return run.wait.waitedAt && now - run.wait.waitedAt < SIT_AFTER_MS;
}

// Questing-classic QC6: the walk a ride is worth at quest work. A mount costs about 2.5 s (its 1.5 s cast, the stop
// before it and the start after it) and a 60 % mount saves 1/7 - 1/11.2 = 0.054 s per yard: even at 47 yd, and from
// about 100 yd on it saves twice what it costs. An order's look reaches about as far, so targets side by side are
// walked
constexpr float RIDE_YARDS = 100.0f;

// Whether a bot on quest work mounts no more: its aim (the held target, its walk or its trip's way; nullopt: none) is
// no ride's worth away. At its order's place without an aim it stays on foot too: the next look names the next aim
inline bool WorksOnFoot(bool arrived, std::optional<float> aimYards)
{
    return aimYards ? *aimYards <= RIDE_YARDS : arrived;
}

// The later of two stamps (0: not yet; stamps wrap, compared as differences)
inline std::uint32_t Later(std::uint32_t a, std::uint32_t b)
{
    return a && (!b || static_cast<std::int32_t>(a - b) > 0) ? a : b;
}

// The last sign that the order goes on at its place: a find, or a tick of its wait for the group or back from another
// player's target. The quiet starts anew after either, so a waiting order's quiet does not run
inline std::uint32_t LastSign(QuestOrderRun const& run) { return Later(run.lastFound, run.wait.at); }

// A tick of a wait that is no find: a member on its way to its group's spot or kept from its targets there (Group), a
// bot that leaves the targets in sight to another player (StandBack)
inline void NoteWait(QuestOrderRun& run, OrderWaitKind kind, std::uint32_t now)
{
    OrderWait& wait = run.wait;
    if (wait.kind != kind || LastSign(run) != wait.at)
        wait.since = Stamp(now);
    wait.kind = kind;
    wait.at = Stamp(now);
}

inline std::uint32_t QuietSince(QuestOrderRun const& run)
{
    return Later(LastSign(run), Later(run.pointAt, run.arrivedAt));
}

// PN44: each drawn place the bot reached starts a quiet of its own for the sit (not for the dry clock: QuietMs), so
// it sits once at every place
inline std::uint32_t SitQuiet(QuestOrderRun const& run) { return Later(QuietSince(run), run.placeAt); }

inline bool SitsDown(QuestOrderRun const& run, bool still, std::uint32_t now)
{
    if (!run.arrivedAt || run.wait.sitting || !still)
        return false;
    std::uint32_t const since = SitQuiet(run);
    if (run.wait.satQuiet == since || now - since < SIT_AFTER_MS)
        return false;
    return !run.stoodAt || now - run.stoodAt >= SIT_AFTER_MS;
}

// sitMs: how long the sit at a drawn place lasts before the next place (SitLengthMs, MovesOn); 0 lasts the quiet
inline void SatDown(QuestOrderRun& run, std::uint32_t now, std::uint32_t sitMs = 0)
{
    run.wait.sitting = true;
    run.wait.satAt = Stamp(now);
    run.wait.satQuiet = SitQuiet(run);
    run.sitMs = sitMs;
}

// The ms it sat; stood by something else, the quiet is not spent
inline std::uint32_t StoodUp(QuestOrderRun& run, std::uint32_t now, bool byOther)
{
    std::uint32_t const sat = run.wait.sitting ? now - run.wait.satAt : 0;
    run.wait.sitting = false;
    if (byOther)
    {
        run.wait.satQuiet = 0;
        run.stoodAt = Stamp(now);
    }
    return sat;
}

// Planner PN44 (PN.50, the user: wait at random places near the expected spawns, so that bots do not all wait on one
// spot and none waits at a node point far from its spawns; move between them; sit at each, to show the wait). The
// places are drawn among the node's member spawns of the entries the order's looks seek (an unreached spawn is no
// member, PN43), a few yards off the drawn spawn; the executor puts the place on the mesh, once per draw. A sit at a
// drawn place lasts SIT_MIN_MS to SIT_MAX_MS (quickorder: a quarter), then the next place is drawn, at another spawn
// where there is one; the order's stay and the paid wait still end it (End). The rolls are the caller's, in [0, 1]
constexpr float PLACE_OFFSET_MIN_YARDS = 1.5f;
constexpr float PLACE_OFFSET_MAX_YARDS = 4.0f;
constexpr std::uint32_t SIT_MIN_MS = 20 * 1000;
constexpr std::uint32_t SIT_MAX_MS = 45 * 1000;

struct WaitPlace
{
    std::uint32_t spot{0};   // the drawn spawn among the order's (ForWaitSpawns), + 1: QuestOrderRun::waitSpot
    std::uint32_t spots{0};  // how many it was drawn among
    Spot spawn;              // the drawn spawn's point
    Spot at;                 // the place, a few yards off it
};

// The spawns the wait's places are drawn among: of an arrived field order at a node, the node's member spawns of the
// entries its looks seek, in the node targets' order
template <typename Visit>
void ForWaitSpawns(NodeView const& view, QuestOrderRun const& run, Visit&& visit)
{
    if (!view.targets || !HasPoint(run))
        return;
    for (NodeSupply const& supply : view.targets->SupplyOf(run.order.node))
    {
        bool const object = supply.kind == FieldKind::Object;
        if (std::none_of(run.seeks.begin(), run.seeks.end(), [&supply, object](QuestOrderSeek const& seek)
                         { return seek.entry == supply.entry && seek.object == object; }))
            continue;
        for (Spot const& spot : view.targets->SpotsOf(supply))
            visit(spot);
    }
}

// A roll in [0, 1] as one of count (count > 0)
inline std::uint32_t RollOf(float roll, std::uint32_t count)
{
    auto const at = static_cast<std::uint32_t>(std::clamp(roll, 0.0f, 1.0f) * static_cast<float>(count));
    return std::min(at, count - 1);
}

// Awareness AV5b (AV.27): whether a blocked walk to the order's aim passes a field spot over (counted with the targets:
// AwarenessRules::PassesBlocked) rather than ending the order: a drawn spot of its node, or the node's point from
// within its arrive distance. `pointYards`: to the node's point; a group's spot (`groupSpot`) is not the bot's to pass
inline bool PassesSpot(QuestOrderRun const& run, std::uint32_t groupSpot, float pointYards)
{
    return HasPoint(run) && run.waitSpot != groupSpot &&
           (run.waitSpot || pointYards <= std::max(run.arriveYards, POINT_YARDS));
}

// AV5b: whether a draw may take this spawn: not passed over in this order, and in no circle that shut a way
template <typename Point>
bool SpotOpen(QuestOrderRun const& run, std::span<BlockedWay::Spot const> shut, Point const& spawn)
{
    for (std::array<float, 3> const& passed : run.passedSpots)
        if (passed[0] == spawn.x && passed[1] == spawn.y && passed[2] == spawn.z)
            return false;
    return std::none_of(shut.begin(), shut.end(),
                        [&run, &spawn](BlockedWay::Spot const& circle)
                        {
                            return circle.mapId == run.order.mapId &&
                                   std::fabs(spawn.z - circle.z) <= circle.bandYards &&
                                   std::hypot(spawn.x - circle.x, spawn.y - circle.y) < circle.radius;
                        });
}

// The next place: a spawn drawn among the wait's open ones (another than the present place's where there are two or
// more), and a point offset from it at a drawn angle and distance. None without one: the node's point is the place
// then
inline std::optional<WaitPlace> DrawPlace(NodeView const& view, QuestOrderRun const& run, float spotRoll,
                                          float angleRoll, float offsetRoll,
                                          std::span<BlockedWay::Spot const> shut = {})
{
    std::uint32_t index = 0;
    std::uint32_t count = 0;
    bool present = false;
    ForWaitSpawns(view, run,
                  [&](Spot const& spot)
                  {
                      ++index;
                      if (!SpotOpen(run, shut, spot))
                          return;
                      ++count;
                      present = present || index == run.waitSpot;
                  });
    if (!count)
        return std::nullopt;
    bool const other = present && count > 1;
    std::uint32_t const pick = RollOf(spotRoll, other ? count - 1 : count);
    WaitPlace place;
    place.spots = count;
    index = 0;
    std::uint32_t taken = 0;
    ForWaitSpawns(view, run,
                  [&](Spot const& spot)
                  {
                      ++index;
                      if (!SpotOpen(run, shut, spot) || (other && index == run.waitSpot))
                          return;
                      if (taken++ == pick)
                      {
                          place.spot = index;
                          place.spawn = spot;
                      }
                  });
    float const angle = std::clamp(angleRoll, 0.0f, 1.0f) * 2.0f * std::numbers::pi_v<float>;
    float const offset =
        PLACE_OFFSET_MIN_YARDS + std::clamp(offsetRoll, 0.0f, 1.0f) * (PLACE_OFFSET_MAX_YARDS - PLACE_OFFSET_MIN_YARDS);
    place.at = {place.spawn.x + offset * std::cos(angle), place.spawn.y + offset * std::sin(angle), place.spawn.z};
    return place;
}

// The drawn place as the order's (the executor's place, on the mesh), or none: the node's point. The bot is not at it
// yet (PlaceNow)
inline void TakePlace(QuestOrderRun& run, std::uint32_t spot, float x, float y, float z)
{
    run.waitDrawn = true;
    run.waitSpot = spot;
    run.waitX = x;
    run.waitY = y;
    run.waitZ = z;
    run.placeAt = 0;
}

// Whether the arrived order draws its first place now: a field order at a node, once per aim
inline bool DrawsPlace(QuestOrderRun const& run) { return run.arrivedAt && !run.waitDrawn && HasPoint(run); }

// A sit's length at a drawn place, from its roll
inline std::uint32_t SitLengthMs(QuestOrderRun const& run, float roll)
{
    float const span = static_cast<float>(SIT_MAX_MS - SIT_MIN_MS);
    return QuickMs(run, SIT_MIN_MS + static_cast<std::uint32_t>(std::clamp(roll, 0.0f, 1.0f) * span));
}

// Whether the sit at a drawn place lasted its length: the bot stands up and the next place is drawn
inline bool MovesOn(QuestOrderRun const& run, std::uint32_t now)
{
    return run.wait.sitting && run.waitSpot && run.sitMs && now - run.wait.satAt >= run.sitMs;
}

// The yards in the plane from a point to the nearest of the wait's spawns; -1 without one (the sit row's spawn_yd)
inline float NearestSpawnYards(NodeView const& view, QuestOrderRun const& run, float x, float y)
{
    float best = -1.0f;
    ForWaitSpawns(view, run,
                  [&best, x, y](Spot const& spot)
                  {
                      float const yards = std::hypot(spot.x - x, spot.y - y);
                      if (best < 0.0f || yards < best)
                          best = yards;
                  });
    return best;
}

// WQ20: whether a point is on the way: walking to it and on to the place is at most the allowance longer than
// walking straight there. Straight yards: the route's real walk is travel's. An allowance of 0 or less takes nothing
inline bool Detour(float botX, float botY, float x, float y, float placeX, float placeY, float allowance)
{
    if (allowance <= 0.0f)
        return false;
    float const extra =
        std::hypot(x - botX, y - botY) + std::hypot(placeX - x, placeY - y) - std::hypot(placeX - botX, placeY - botY);
    return extra <= allowance;
}

// Questing-2 QS25a (QS.16, QS.23): whether a target is one of the order's place, on its map. On an order at a node: a
// spawn the node holds (one the dataset does not hold, an event's or one held out, is not, however near), or a target
// without a spawn (summoned) within the reach of the node's point. On an order at no node (a way, a test order at a
// point) or without a dataset: any target within the reach of the point. Straight yards in the plane. Questing-3
// QT29: it aims the orders at NPCs and takes the targets of a walk and of a way; an arrived field order's targets are
// not asked of it (OnOrder)
inline bool AtPlace(QuestOrder const& order, NodeView const& view, FieldKind kind, std::uint32_t spawn,
                    std::uint32_t mapId, float x, float y)
{
    if (mapId != order.mapId)
        return false;
    if (order.node && view.targets && spawn)
        return view.targets->Holds(order.node, NodeKindOf(kind), spawn);
    return std::hypot(x - order.x, y - order.y) <= view.reachYards;
}

// WQ20, questing-3 QT29 (QT.12): whether the order takes a target, on its map. A field order that has arrived takes
// every one, whichever node holds it (Pick counts the walk, so a far one loses to a near one). Before the arrival, and
// on a way or an order at NPCs at any time: one of its place (AtPlace), or, while the bot walks to the place, one on
// the way within the allowance. The executor's target choice (ValidTarget, the seeks) asks it too, so a nearer target
// off the way is not the one held
inline bool OnOrder(QuestOrder const& order, NodeView const& view, PickAsk const& ask, FieldKind kind,
                    std::uint32_t spawn, std::uint32_t mapId, float x, float y)
{
    if (mapId != order.mapId)
        return false;
    if (order.word == QuestOrderWord::Field && !ask.onWay)
        return true;
    return AtPlace(order, view, kind, spawn, mapId, x, y) ||
           (ask.onWay && Detour(ask.x, ask.y, x, y, order.x, order.y, order.allowanceYards));
}

// Questing-3 QT29: whether a target is one only an arrived field order takes: on its map and not of its place
// (AtPlace). The executor writes one decision row per such target it holds (`off_node`): the night's list of how far
// from the order's node the bots work
inline bool OffPlace(QuestOrder const& order, NodeView const& view, PickAsk const& ask, FieldKind kind,
                     std::uint32_t spawn, std::uint32_t mapId, float x, float y)
{
    return order.word == QuestOrderWord::Field && !ask.onWay && mapId == order.mapId &&
           !AtPlace(order, view, kind, spawn, mapId, x, y);
}

// The executor's look (its seek) at most this often, off a trip and on one (LookDue; NewRpgQuestCamp.h QUEST_SCAN_MS)
constexpr std::uint32_t SCAN_MS = 2 * 1000;

// Whether the look is due: none yet (a target let go zeroes the stamp, so the next look is at once), or SCAN_MS since
constexpr bool LookDue(std::uint32_t lastScan, std::uint32_t sinceMs) { return !lastScan || sinceMs >= SCAN_MS; }

// Planner PN48 (PLAN 3.13, PN.56 shape a): what the follower of a held trip does with its tick (NewRpgTravelAction)
// while the trip carries a bot whose quest order the do-quest status holds. On foot on a walk leg (the givers' gate,
// StatusEnd::FollowerTakesGivers) it yields to the executor (3.0) when the order's look is due, as off a trip, and for
// the engage of a target the executor holds, while the trip is aside and its clocks pause; else it steps the trip, and
// on a flight, a vessel's leg or another status's trip always. The executor's yielded look that holds nothing ends its
// pass at once (DoOrder): the trip is the walk, and a kill's end lets the trip step on from there. PN48 fix (as QT38's
// StatusEnd::FollowerGiver): the hold yields only while the engage acts by itself. Once the held target's approach
// waits on a trip (carried: the status's trip under way to it, or a stand reached only by a trip, which the approach
// steps through this follower), the trip steps and the executor is not asked again before the trip ends, so the
// answer cannot turn back while the trip lasts; the target stays held for the approach after it
enum class TripYield : std::uint8_t
{
    Step,   // the follower steps the trip
    Look,   // the executor looks this tick; the trip's clocks go on
    Target  // the executor engages its held target; the trip is aside
};

constexpr TripYield YieldOf(std::uint32_t holder, bool ordered, bool onFoot, bool walking, bool lookDue, bool held,
                            bool carried)
{
    if (holder != StatusEnd::STATUS_DO_QUEST || !ordered || !StatusEnd::FollowerTakesGivers(holder, onFoot, walking))
        return TripYield::Step;
    if (held)
        return carried ? TripYield::Step : TripYield::Target;
    return lookDue ? TripYield::Look : TripYield::Step;
}

// Awareness-5 AX40: whether a walk that found no way round a creature is the order's own: with no trip under it, or
// to its held target while the trip stands aside for it (TripYield::Target). Any other is the trip's leg's
constexpr bool OwnsGiveUp(bool trip, bool aside, bool walksToTarget) { return !trip || (aside && walksToTarget); }

// Planner-3 PV5: what the held target keeps of the approach's memory (GoTo's approach walk). A trip first (its byTrip)
// is the target's it was taken for: a held target that is not that one drops the memory, so its approach searches its
// own region, and a trip it then takes is its own, which YieldOf's carried steps. Kept, the approach drove the let-go
// target's trip unsearched while the follower held it aside (not carried): the bot stood to the walk stall, target
// after target (w8 bot 51). Without a trip first nothing is kept wrongly: GoTo::RepickStand searches for another object
constexpr bool KeepsApproach(bool byTrip, bool tripIsHeldTarget) { return !byTrip || tripIsHeldTarget; }

// questing WQ33: a held target whose stand point or walk is refused (its pass-over `walk`: no stand point the mesh
// carries, or a walk that gains nothing) counts against its need, not the target: the STAND_REFUSALS-th closes the
// need, which no target is held for again, and that need's quest is given up with NO_STAND (one failure row). A lone
// quest's executor (no order) counts its one need so and ends its status. A credit of the need (CarryRefusals) or an
// act at one of its targets (StandWorked) clears the count; a closed need stays closed while its order runs
constexpr std::uint8_t STAND_REFUSALS = 3;
constexpr char const* NO_STAND = "no_stand";

// One refusal of a need's count: true when it is the one that closes the need (once; a closed count stays closed)
inline bool StandRefused(std::uint8_t& refusals)
{
    if (refusals >= STAND_REFUSALS)
        return false;
    return ++refusals == STAND_REFUSALS;
}

inline bool StandClosed(std::uint8_t refusals) { return refusals >= STAND_REFUSALS; }

// An act at a target of the need (an attack, a use, a loot): the count starts again, unless the need is closed
inline void StandWorked(std::uint8_t& refusals)
{
    if (!StandClosed(refusals))
        refusals = 0;
}

// Closes a need for its order, which goes on with its other needs: one whose targets give no stand point
// (StandRefused), whose use cannot be done (no item, refused) or whose trigger gave nothing
// (QuestExec::ExploreAct::Tried). True once per need, when no other need of its quest closed before (a quest given
// up for it has one failure row per order). A closed need is worked no more, so the finds stop and every order
// still ends (End)
inline bool CloseNeed(std::span<QuestOrderOpen> open, std::size_t need)
{
    if (need >= open.size())
        return false;
    bool const again = open[need].givenUp;
    open[need].refusals = STAND_REFUSALS;
    open[need].givenUp = true;
    for (std::size_t at = 0; at < open.size(); ++at)
        if (at != need && open[at].quest == open[need].quest && (StandClosed(open[at].refusals) || open[at].givenUp))
            return false;
    return !again;
}

// Questing-3 QT32 (QT.20): an open explore need of an order at its area trigger, the trigger's map and centre. The
// executor lists the needs whose quest has not explored yet (an explored slot has no explore need)
struct TriggerSpot
{
    std::uint32_t need{0};  // into QuestOrderRun::open
    std::uint32_t trigger{0};
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
};

// Whether a field order works the explore need at this trigger: on the order's map within the reach of its point (as
// a summoned target is the order's, AtPlace), the need open and not closed
inline bool WorksTrigger(TriggerSpot const& spot, std::span<QuestOrderOpen const> open, QuestOrder const& order,
                         float reachYards)
{
    if (order.word != QuestOrderWord::Field || spot.need >= open.size() || !open[spot.need].left ||
        StandClosed(open[spot.need].refusals) || spot.mapId != order.mapId)
        return false;
    float const dx = spot.x - order.x;
    float const dy = spot.y - order.y;
    return dx * dx + dy * dy <= reachYards * reachYards;
}

// The explore need an arrived field order walks into, when its look found nothing to take (DoOrder: after the look,
// before the empty report): the one it works (worked: its index into open, or open.size()), else the nearest to the
// bot. An explore need has no source, so no look finds it (the order seeks none for it): before QT32 an order never
// entered a trigger, and an order of explore needs alone waited at its point and ended dry
inline std::optional<std::size_t> PickTrigger(std::span<TriggerSpot const> spots, QuestOrderRun const& run,
                                              float reachYards, std::size_t worked, float botX, float botY)
{
    if (!run.arrivedAt)
        return std::nullopt;
    std::optional<std::size_t> best;
    float bestSq = 0.0f;
    for (std::size_t at = 0; at < spots.size(); ++at)
    {
        TriggerSpot const& spot = spots[at];
        if (!WorksTrigger(spot, run.open, run.order, reachYards))
            continue;
        if (spot.need == worked)
            return at;
        float const dx = spot.x - botX;
        float const dy = spot.y - botY;
        float const sq = dx * dx + dy * dy;
        if (!best || sq < bestSq)
        {
            best = at;
            bestSq = sq;
        }
    }
    return best;
}

// Whether a candidate is one the order takes: its need open and not closed (WQ33), not left by awareness (QS16a), of
// the place or on the way (OnOrder)
inline bool Takes(Candidate const& candidate, std::span<QuestOrderOpen const> open, QuestOrder const& order,
                  NodeView const& view, PickAsk const& ask)
{
    return candidate.need < open.size() && open[candidate.need].left > 0 &&
           !StandClosed(open[candidate.need].refusals) && MayTake(candidate.judged) &&
           OnOrder(order, view, ask, candidate.kind, candidate.spawn, candidate.mapId, candidate.x, candidate.y);
}

// Questing-2 QS25b (QS.25): the candidate the order takes that is worth most per second, the walk to it at run speed
// and its kill's or use's seconds counted (ties, and candidates worth nothing, go to the nearer; then the first); none
// when it takes none. One worth nothing is picked only when the order takes no candidate with a value
inline std::optional<std::size_t> Pick(std::span<Candidate const> candidates, std::span<QuestOrderOpen const> open,
                                       QuestOrder const& order, NodeView const& view, PickAsk const& ask)
{
    std::optional<std::size_t> best;
    float bestScore = 0.0f;
    float bestYards = 0.0f;
    float const speed = std::max(ask.runSpeed, 1.0f);
    for (std::size_t at = 0; at < candidates.size(); ++at)
    {
        Candidate const& candidate = candidates[at];
        if (!Takes(candidate, open, order, view, ask))
            continue;
        float const yards = std::hypot(candidate.x - ask.x, candidate.y - ask.y);
        float const score = candidate.value / (yards / speed + QuestFields::SecondsPerTarget(candidate.kind));
        if (!best || score > bestScore || (score == bestScore && yards < bestYards))
        {
            best = at;
            bestScore = score;
            bestYards = yards;
        }
    }
    return best;
}

// Questing-2 QS16a: Pick, asking awareness of each creature the pick would return, in Pick's order (QS25b: the most
// worth per second first), until one is taken (judge: a candidate to its answer; Unasked, a creature it does not ask
// of, is a take). A left or unknown one keeps its answer for the look and the next by Pick is tried; an object is
// never asked, nor a candidate twice, so every call ends after at most one answer per candidate. With none taken, the
// best of those that can be pulled out of their group is (awareness-supervised AV.53)
template <typename Judge>
std::optional<std::size_t> PickJudged(std::span<Candidate> candidates, std::span<QuestOrderOpen const> open,
                                      QuestOrder const& order, NodeView const& view, PickAsk const& ask,
                                      Judge const& judge)
{
    while (std::optional<std::size_t> const at = Pick(candidates, open, order, view, ask))
    {
        Candidate& candidate = candidates[*at];
        if (candidate.kind == FieldKind::Object || candidate.judged == TargetJudgement::Take)
            return at;
        TargetJudgement const answer = judge(static_cast<Candidate const&>(candidate));
        candidate.judged = answer == TargetJudgement::Unasked ? TargetJudgement::Take : answer;
        if (candidate.judged == TargetJudgement::Take)
            return at;
    }
    for (Candidate& candidate : candidates)
        if (candidate.judged == TargetJudgement::Pull)
            candidate.judged = TargetJudgement::Take;
    return Pick(candidates, open, order, view, ask);
}

// Questing-2 QS25b: whether a seek's entries list the kind a pick chose (0: none chosen); a seek that does searches
// that kind alone, so the pick holds for a need of several kinds
inline bool Lists(std::span<std::uint32_t const> entries, std::uint32_t entry)
{
    return entry && std::find(entries.begin(), entries.end(), entry) != entries.end();
}

// Questing-2 QS26: narrows a seek's entries to the kind a pick chose (0: none chosen). On an order the pick of a loot
// or chest objective (orderSource) is one of the order's seeks, which hold every source of the need above the chance
// floor, while the objective's list stops at SEEK_ENTRIES: the pick is sought though the list lacks it. Any other seek
// narrows only to a kind its list holds (a use chain's seek of its foes is not for a picked use target)
inline void Narrow(std::vector<std::uint32_t>& entries, std::uint32_t only, bool orderSource)
{
    if (only && (orderSource || Lists(entries, only)))
        entries.assign(1, only);
}

// Whether a need the order expects still has credits left in the log
inline bool ExpectedOpen(QuestOrder const& order, std::span<QuestOrderOpen const> open)
{
    for (QuestOrderNeed const& expected : order.expected)
        for (QuestOrderOpen const& need : open)
            if (need.left && need.quest == expected.quest && need.objective == expected.objective)
                return true;
    return false;
}

// The end a tick finds, if any. finding: a candidate the order takes is in reach this tick (or the bot works one).
// WQ19b: whether an expected need is a hand-in still open: the bot has not handed that quest in
inline bool HandInOpen(QuestOrderNeed const& expected, std::span<QuestOrderOpen const> open)
{
    return expected.objective == QuestFields::HAND_IN &&
           std::any_of(open.begin(), open.end(), [&expected](QuestOrderOpen const& need)
                       { return need.left && need.quest == expected.quest && need.objective == QuestFields::HAND_IN; });
}

// Whether a hand-in the order expects is still open
inline bool HandInOpen(QuestOrder const& order, std::span<QuestOrderOpen const> open)
{
    return std::any_of(order.expected.begin(), order.expected.end(),
                       [open](QuestOrderNeed const& expected) { return HandInOpen(expected, open); });
}

// An order at NPCs (word hand_in; questing WQ18b part 3): its planned stay is its hand-ins' and takes' seconds, too
// short for the walk between two NPCs of a hub and shorter than the look time. Both its bounds last the look time
// longer, so at the NPC the look's verdict (no_ender, dry) comes before the clock's, and an NPC that gives nothing
// ends the order by a word that bounds its return (a failure row: the quest's second give-up ends its need)
inline std::uint32_t NpcSlackMs(QuestOrder const& order) { return order.word == QuestOrderWord::HandIn ? LOOK_MS : 0; }

// The quiet of an arrived order: since the arrival or the last sign, the later of them. Questing-3 QT10: an order at a
// node's point counts from the point or a sign since the arrival instead, the later of them, and has no quiet before
// either: a long way from the arrival to the point (a cave, a keep) is no empty place. A point never reached ends at
// the stay (End)
inline std::uint32_t QuietMs(QuestOrderRun const& run, std::uint32_t now)
{
    std::uint32_t const sign = LastSign(run);
    if (HasPoint(run))
    {
        bool const counts = sign && Later(sign, run.arrivedAt) == sign;
        std::uint32_t const since = Later(run.pointAt, counts ? sign : 0);
        return since ? now - since : 0;
    }
    std::uint32_t const atPlace = now - run.arrivedAt;
    return sign ? std::min(atPlace, now - sign) : atPlace;
}

// Questing-2 QS16a: awareness left a candidate since the quiet began, so the place is not empty: it holds targets
// the bot does not take
inline bool LeftInQuiet(QuestOrderRun const& run, std::uint32_t now)
{
    return run.lastLeft && now - run.lastLeft <= QuietMs(run, now);
}

// Questing-3 QT30 (QT.12, QT.19): an arrived field order whose look found no target of an open need reports its
// node as seen empty, and the planner is asked at once (Planner::NodeSeenEmpty) instead of after the look time.
// EmptyHolds: the node was reported and no sign came since (LastSign), so it is not reported again; one report per
// emptiness
inline bool EmptyHolds(QuestOrderRun const& run)
{
    return run.emptyAt && Later(LastSign(run), run.emptyAt) == run.emptyAt;
}

// Whether a look that found nothing saw the node empty (yards: the bot's distance to its aim; busy: it fights or has
// loot to take). Only a look that covers the node says so: the bot stands at the node's point, where it sees the
// node's reach (the arrival is 50 yd beyond the reach, farther than a look sees). And only when nothing else explains
// the look: an order that seeks nothing (explore needs), one aimed at an NPC, one at no node and a way are never
// empty, a candidate awareness left since the quiet began is a target (the look time's end names it danger), and a
// bot that fights or loots has not looked around yet. Planner PN44: with a drawn place, the bot stands at it (yards
// to it), among the sought spawns; the look takes any target within its 100 yd (no sight line: a target behind a
// wall is walked to, not waited beside), so none taken there means none within sight of the spawns
inline bool SeesEmpty(QuestOrderRun const& run, float yards, std::uint32_t now, bool busy)
{
    QuestOrder const& order = run.order;
    if (order.word != QuestOrderWord::Field || !order.node || run.aimNpc || run.seeks.empty())
        return false;
    if (!run.pointAt || yards > WaitYards(run) || busy || EmptyHolds(run))
        return false;
    return !LeftInQuiet(run, now);
}

// The report: a new emptiness, which no wait is paid for yet
inline void ReportEmpty(QuestOrderRun& run, std::uint32_t now)
{
    run.emptyAt = Stamp(now);
    run.wait.paidSince = 0;
    run.wait.paidMs = 0;
    run.wait.kind = OrderWaitKind::None;
    run.respawnMs = 0;
}

// QT30: the plan taken after the report begins with this very order (GoalApply::KeptMinutes), so the planner chose
// the wait for its respawns over every other stop, for the time it priced the stay at. The wait begins once per
// emptiness: a later plan with the same first stop does not start it anew, and a find ended the emptiness and with it
// the wait. An unpriced stay (0 minutes) begins none: the look time bounds it. True: the wait began now
inline bool BeginPaidWait(QuestOrderRun& run, std::uint32_t now, float pricedMinutes)
{
    if (!EmptyHolds(run) || run.wait.paidSince || (!(pricedMinutes > 0.0f) && !run.respawnMs))
        return false;
    run.wait.kind = OrderWaitKind::Respawn;
    run.wait.since = run.wait.paidSince = Stamp(now);
    run.wait.paidMs = std::max(QuickMs(run, MinutesMs(std::max(pricedMinutes, 0.0f))), run.respawnMs);
    return true;
}

inline bool PaidWait(QuestOrderRun const& run) { return run.wait.paidSince && EmptyHolds(run); }

// Planner-3 PV7: the bot waits at its node, reported empty and nothing found since, for a known respawn (PV6's
// respawnMs); the camp trigger's cause spawn asks only between two such bots. O(1)
inline bool AwaitsRespawn(QuestOrderRun const& run) { return run.respawnMs && EmptyHolds(run); }

// The end of a quiet that lasted its bound: no_ender while an expected hand-in is open (WQ19b), else danger when a
// candidate was left by awareness since the quiet began (questing-2 QS16a: every target the place showed was one it
// leaves; one taken is a find and starts the quiet again), else dry
inline QuestOrderEnd QuietEnd(QuestOrderRun const& run, std::uint32_t now)
{
    if (HandInOpen(run.order, run.open))
        return QuestOrderEnd::NoEnder;
    return LeftInQuiet(run, now) ? QuestOrderEnd::Danger : QuestOrderEnd::Dry;
}

// The bound of an order's walk before its arrival, in acting minutes (NoteActing)
inline float WalkBoundMinutes(QuestOrder const& order)
{
    return std::min(WALK_SLACK * order.walkMinutes + order.minutes, MAX_MINUTES);
}

// A newer order first; then the plan's end (done: an order that expects needs and has none open; arrived: a way at its
// place once it holds no target, WQ20b); then the stay (from the arrival; without one, twice the planned walk plus the
// stay from the start, the last count of the log or (WQ43, L4) the last new best distance to the aim, NoteCloser: a bot
// that earns on the way or still closes on its aim is working, not stuck; the counts are finite and each new best is
// CLOSER_YARDS nearer, so every order ends, one bound after it last counted or came nearer); then the quiet at the
// place (QuietEnd). A wait the planner paid for (questing-3 QT30, BeginPaidWait) is quiet for its priced time, which
// may be longer or shorter than the look time, and ends dry then: the one wait whose dry end says the place does not
// give what the plan priced. Every other quiet ends after the look time, the bound for an order no plan answered. The
// stay stands before both, and ends a wait that still holds as the wait's own end does (QuietEnd), not `time`: a price
// may reach the whole stay and the wait begins after the arrival, and only that end writes the dry memory that keeps
// the price from sending the bot back for ever (QT30 review). A stay that ends with a target or after a find is `time`
inline std::optional<QuestOrderEnd> End(QuestOrderRun const& run, std::uint32_t now, bool finding)
{
    if (run.replaced)
        return QuestOrderEnd::Replaced;
    QuestOrder const& order = run.order;
    if (order.end == QuestOrderEnd::Done && !order.expected.empty() && !ExpectedOpen(order, run.open))
        return QuestOrderEnd::Done;
    if (order.end == QuestOrderEnd::Arrived && run.arrivedAt && !finding)
        return QuestOrderEnd::Arrived;
    if (!run.arrivedAt)
    {
        if (!run.startedAt)
            return std::nullopt;
        // the start counts the log, so its count is the start's stamp until a credit comes
        // AU3d, AU.26: the time the bot could not walk (a fight, a recovery or rest) since the stamp is not counted
        auto const since = [&run, now](std::uint32_t stamp, std::uint32_t pausedAt)
        {
            std::uint32_t const wall = now - stamp;
            return wall - std::min(run.pausedMs - pausedAt, wall);
        };
        std::uint32_t walked = run.lastCount ? since(run.lastCount, run.pausedAtCount) : since(run.startedAt, 0);
        if (run.closerAt)
            walked = std::min(walked, since(run.closerAt, run.pausedAtCloser));
        if (walked >= MinutesMs(WalkBoundMinutes(order)) + NpcSlackMs(order))
            return QuestOrderEnd::Time;
        return std::nullopt;
    }
    std::uint32_t const atPlace = now - run.arrivedAt;
    // WQ18b part 3: an order at NPCs counts its stay from the last count of the log too (each hand-in and each take
    // restarts it, as a credit restarts the walk's bound); a field's stay is the planned one, from the arrival
    bool const atNpc = order.word == QuestOrderWord::HandIn;
    std::uint32_t const stayed = atNpc && run.lastCount ? std::min(atPlace, now - run.lastCount) : atPlace;
    // planner-3 PV6: a wait for a known respawn outlasts the stay (bounded by its paidMs)
    bool const awaits = run.respawnMs && PaidWait(run) && now - run.wait.paidSince < run.wait.paidMs;
    if (!awaits && stayed >= QuickMs(run, MinutesMs(order.minutes)) + NpcSlackMs(order))
        return PaidWait(run) && !finding ? QuietEnd(run, now) : QuestOrderEnd::Time;
    // Groups-guilds WS18g (WS.65): a member that waits at its group's service stop waits its stay out; no quiet there
    if (finding || order.stop == QuestStopKind::Service)
        return std::nullopt;
    if (PaidWait(run))
        return now - run.wait.paidSince >= run.wait.paidMs ? std::optional<QuestOrderEnd>(QuietEnd(run, now))
                                                           : std::nullopt;
    return QuietMs(run, now) >= QuickMs(run, LOOK_MS) ? std::optional<QuestOrderEnd>(QuietEnd(run, now)) : std::nullopt;
}

// Questing-3 QT29 (QT.15): whether a field order is working, asked each time a plan is taken: it holds a target, or
// its last sign (LastSign: a find or a wait of its own) lies within the look time. A route planned for
// another reason than a quest turned complete does not end such an order (GoalApply::RefreshRoute); its own ends (End)
// bound how long the route waits
inline bool Working(QuestOrderRun const& run, std::uint32_t now, bool holds)
{
    if (run.order.word != QuestOrderWord::Field)
        return false;
    std::uint32_t const sign = LastSign(run);
    return holds || (sign && now - sign < LOOK_MS);
}

// Questing-3 QT29 (QT.12, QT.15): who chooses the bot's next fight. At its place a field order does, alone, where it
// takes targets (its map): its looks cover every open need of the bot's log (Pick), so grind picks nothing for that
// bot (GrindTargetValue). The engine ranks grind's attack above the executor: a bot whose grind found a fight after
// each kill gave the executor no tick, so no credit was noted, no plan asked at a completion and no end reached. At
// its place: arrived, or within the arrival's yards of its aim (yards: the bot's distance to the aim, as DoOrder
// measures it), where the executor's next tick marks the arrival; grind is asked first, so the rule cannot wait for
// that mark (an order begun among grind's kinds would never get it). What attacks the bot is fought as before. On the
// walk to the place, on a way and at NPCs the order takes only what its place and the way's allowance give, and grind
// keeps its own reach rule (WQ20). The choice goes back to grind with the order: at each of its ends (End: at the
// latest its stay after the arrival), at a new aim away from the bot (the arrival is forgotten) and on another map
inline bool ChoosesFights(QuestOrderRun const& run, std::uint32_t mapId, float yards)
{
    return run.order.word == QuestOrderWord::Field && mapId == run.order.mapId &&
           (run.arrivedAt != 0 || ArrivesNow(run, yards));
}

// The status end of an order's end: done finishes; time, dry and danger (QS16a) end by the clock; a way arrives; a
// newer order ends it as an order does. Only no_ender (WQ19b, WQ.43 point 6: the failed hand-in) is Abandoned, which
// writes the failure row at the status door (NewRpgStatusEnd.cpp). The planned takes an end leaves open at their giver
// get theirs from the order's end, whatever its outcome (RefusedTakes, WQ18c)
constexpr StatusEnd::Outcome OutcomeOf(QuestOrderEnd end)
{
    switch (end)
    {
        case QuestOrderEnd::Done:
            return StatusEnd::Outcome::Finished;
        case QuestOrderEnd::Arrived:
            return StatusEnd::Outcome::Arrived;
        case QuestOrderEnd::Time:
        case QuestOrderEnd::Dry:
        case QuestOrderEnd::Bags:       // WQ18b: the bags refused the hand-ins; no failure row either
        case QuestOrderEnd::Danger:     // QS16a: not StatusEnd's Danger, which stalls the whole run (GoalInterface.h)
        case QuestOrderEnd::Stall:      // questing-4 QU35: the stall net
        case QuestOrderEnd::EnderAway:  // planner PT5: the ender is away; no failure row, the quest is held
            return StatusEnd::Outcome::TimedOut;
        case QuestOrderEnd::Replaced:
            return StatusEnd::Outcome::Ordered;
        case QuestOrderEnd::NoEnder:
            return StatusEnd::Outcome::Abandoned;
    }
    return StatusEnd::Outcome::TimedOut;
}

// The log's open needs as the order counts them: every need with credits left, in the needs' order
inline std::vector<QuestOrderOpen> Open(std::span<QuestFields::Need const> needs)
{
    std::vector<QuestOrderOpen> open;
    for (QuestFields::Need const& need : needs)
        if (need.left)
            open.push_back({need.quest, need.objective, need.left});
    return open;
}

// WQ33: a recount of the needs keeps each need's refusals from the count before while it gained no credit (its credits
// left the same); a credit clears them. The last ask of its item stays either way
inline void CarryRefusals(std::span<QuestOrderOpen const> before, std::span<QuestOrderOpen> after)
{
    for (QuestOrderOpen& need : after)
        for (QuestOrderOpen const& was : before)
            if (was.quest == need.quest && was.objective == need.objective)
            {
                need.refusals = was.left == need.left ? was.refusals : 0;
                need.givenUp = was.givenUp;
                need.askedAt = was.askedAt;
                need.waitMs = was.waitMs;
            }
}

// Questing-2 QS25a: whether the need is worked at the node as the route finds its nodes (NodeRoute::NodesOfNeed: the
// nodes that hold a spawn of a source, else a key of its places; a wide need none). Node 0 or no dataset: no
inline bool NeedAtNode(NodeView const& view, QuestFields::Need const& need, std::uint32_t node)
{
    if (!node || !view.targets)
        return false;
    std::vector<std::uint32_t> const nodes = NodeRoute::NodesOfNeed(*view.targets, need).nodes;
    return std::binary_search(nodes.begin(), nodes.end(), node);
}

// What an order at a node expects of the objectives: every open objective of the log (no hand-in: ExpectHandIns; no
// take: WQ31's) worked at the node (NeedAtNode), all its credits
inline std::vector<QuestOrderNeed> Expect(NodeView const& view, std::span<QuestFields::Need const> needs,
                                          std::uint32_t node)
{
    std::vector<QuestOrderNeed> expected;
    for (QuestFields::Need const& need : needs)
        if (need.left && need.objective != QuestFields::HAND_IN && need.objective != QuestFields::TAKE &&
            NeedAtNode(view, need, node))
            expected.push_back({need.quest, need.objective, need.left});
    return expected;
}

// WQ19b: the hand-ins an order at a node expects: every ready quest of the log (an open hand-in need) with an ender
// the node holds (NeedAtNode), one credit each
inline std::vector<QuestOrderNeed> ExpectHandIns(NodeView const& view, std::span<QuestFields::Need const> needs,
                                                 std::uint32_t node)
{
    std::vector<QuestOrderNeed> expected;
    for (QuestFields::Need const& need : needs)
        if (need.left && need.objective == QuestFields::HAND_IN && NeedAtNode(view, need, node))
            expected.push_back({need.quest, need.objective, 1});
    return expected;
}

// WQ19b: the quests of the order's open hand-in needs the bot has handed in now (rewarded(quest): the game's reward
// status), each once
template <typename Rewarded>
std::vector<std::uint32_t> HandedIn(std::span<QuestOrderOpen const> open, Rewarded const& rewarded)
{
    std::vector<std::uint32_t> quests;
    for (QuestOrderOpen const& need : open)
        if (need.objective == QuestFields::HAND_IN && need.left && rewarded(need.quest) &&
            std::find(quests.begin(), quests.end(), need.quest) == quests.end())
            quests.push_back(need.quest);
    return quests;
}

// WQ19b: a hand-in on the order: each quest HandedIn finds counts once in handIns, its needs close and the dry clock
// restarts (a hand-in is the place giving something). Returns how many; the caller counts the log again when any
template <typename Rewarded>
std::uint32_t NoteHandIns(QuestOrderRun& run, std::uint32_t now, Rewarded const& rewarded)
{
    std::vector<std::uint32_t> const quests = HandedIn(std::span<QuestOrderOpen const>(run.open), rewarded);
    for (QuestOrderOpen& need : run.open)
        if (need.objective == QuestFields::HAND_IN &&
            std::find(quests.begin(), quests.end(), need.quest) != quests.end())
            need.left = 0;
    run.handIns = static_cast<std::uint16_t>(std::min<std::size_t>(run.handIns + quests.size(), 0xFFFF));
    if (!quests.empty())
        run.lastFound = Stamp(now);
    return static_cast<std::uint32_t>(quests.size());
}

// WQ19b: the quests an order's no_ender end gives up, one failure row each: the hand-ins it expected that are still
// open (none for a quest handed in, none for a ready quest it did not expect)
inline std::vector<std::uint32_t> NoEnderQuests(QuestOrderRun const& run)
{
    std::vector<std::uint32_t> quests;
    for (QuestOrderNeed const& expected : run.order.expected)
        if (HandInOpen(expected, run.open) && std::find(quests.begin(), quests.end(), expected.quest) == quests.end())
            quests.push_back(expected.quest);
    return quests;
}

// questing-4 QU18: whether the giver ends a quest of a hand-in the order expects. The order's arrival ends that giver's
// skip, so a skip of the trip's rule does not hide the ender from it; every other skip stays. isEnder(giver, quest):
// whether the giver ends the quest
template <class Giver, class IsEnder>
bool ExpectedEnder(QuestOrder const& order, Giver const& giver, IsEnder&& isEnder)
{
    for (QuestOrderNeed const& need : order.expected)
        if (need.objective == QuestFields::HAND_IN && isEnder(giver, need.quest))
            return true;
    return false;
}

// WQ18b: the takes an order expects are open needs while the bot can still take them (takeable(quest): not in its
// log, not handed in, not given up). The log's needs (QuestFields::Needs) hold none, because a quest not yet taken is
// in no log: an order of takes only found nothing open and ended done at its first tick. Appended after the log's
// needs, so the seeks' indexes into `open` stay
template <typename Takeable>
void OpenTakes(std::vector<QuestOrderOpen>& open, QuestOrder const& order, Takeable const& takeable)
{
    for (QuestOrderNeed const& expected : order.expected)
        if (expected.objective == QuestFields::TAKE && takeable(expected.quest) &&
            std::none_of(open.begin(), open.end(), [&expected](QuestOrderOpen const& need)
                         { return need.quest == expected.quest && need.objective == QuestFields::TAKE; }))
            open.push_back({expected.quest, QuestFields::TAKE, 1});
}

// Groups-guilds WS13b: a need of the group's plan the bot helps with: another member's (members set) with no credit
// the plan expects of the bot's own log at this stop (GroupRoute's projection); hand-ins and takes are each member's
inline bool HelpNeed(QuestOrderNeed const& need)
{
    return need.credits == 0 && need.members != 0 && need.objective != QuestFields::HAND_IN &&
           need.objective != QuestFields::TAKE;
}

// WS13b: an order of help needs alone (a stop where the bot's own log gains nothing): a newer share of the group's
// plan replaces it whenever that share begins elsewhere, not only at a breaking moment (PlannerService's TakeGoals)
inline bool HelpOnly(QuestOrder const& order)
{
    return !order.expected.empty() && std::all_of(order.expected.begin(), order.expected.end(), HelpNeed);
}

// WS13b: the help needs an order expects are open needs of its count while the bot's log holds no open need of that
// objective and the bot can help (helps(quest, objective): the objective has creatures to seek), one credit left each
// ("the group's": the helper's log gains none, so it is never counted down and the order ends by its stay or its
// quiet, never done). Appended after the log's needs and the takes, so the seeks' indexes into `open` stay. The
// helper's kills give the members' credit: the core credits a kill to every member of the tapper's group near it
template <typename Helps>
void OpenHelps(std::vector<QuestOrderOpen>& open, QuestOrder const& order, Helps const& helps)
{
    for (QuestOrderNeed const& expected : order.expected)
        if (HelpNeed(expected) &&
            std::none_of(open.begin(), open.end(), [&expected](QuestOrderOpen const& need)
                         { return need.quest == expected.quest && need.objective == expected.objective; }) &&
            helps(expected.quest, expected.objective))
            open.push_back({expected.quest, expected.objective, 1, 0, true});
}

// WS13b: a newer share of the same stop (QT46's needs, NewRpgInternal::MarkOrderNeeds) keeps each help need open while
// it still expects it and closes one it no longer does (its member has its credits), in place, so the seeks' indexes
// stay; OpenHelps then adds the new ones
inline void KeepHelps(std::span<QuestOrderOpen> open, QuestOrder const& order)
{
    for (QuestOrderOpen& need : open)
        if (need.help)
            need.left = std::any_of(order.expected.begin(), order.expected.end(),
                                    [&need](QuestOrderNeed const& expected)
                                    {
                                        return HelpNeed(expected) && expected.quest == need.quest &&
                                               expected.objective == need.objective;
                                    })
                            ? 1
                            : 0;
}

// WS13b: whether a pick's need (its quest and objective) is a help need still open: its target stays held though the
// bot's log has no open objective for it (the executor's PickOpen)
inline bool HelpOpen(std::span<QuestOrderOpen const> open, std::uint32_t quest, std::uint32_t objective)
{
    return std::any_of(open.begin(), open.end(), [quest, objective](QuestOrderOpen const& need)
                       { return need.help && need.left && need.quest == quest && need.objective == objective; });
}

// WQ18b: whether a need an order expects is open for the bot now (GoalApply::AdvanceRoute's test, over the same count
// of the log as the order's own): a take while its quest can still be taken, any other need while the log's need has
// credits left
template <typename Takeable>
bool NeedOpen(std::span<QuestOrderOpen const> open, QuestOrderNeed const& need, Takeable const& takeable)
{
    if (need.objective == QuestFields::TAKE)
        return takeable(need.quest);
    return std::any_of(open.begin(), open.end(), [&need](QuestOrderOpen const& one)
                       { return one.left && one.quest == need.quest && one.objective == need.objective; });
}

// WQ18b: the end the executor names when End finds one. A hand-in the bags refuse (bagsRefuse(quest): the quest is
// ready and only the room for its reward is missing; since WQ43 the bot makes room at the ender, so this is left only
// when nothing it may destroy covers the reward) is no failed hand-in: its need closes, so it gets no failure row
// (NoEnderQuests) and the log upkeep keeps the ready quest (QuestLogRules' Abandon drops no ready quest). When every
// expected hand-in still open is such a one, no_ender becomes `bags` (ends by the clock, no row: the bot comes back
// with room); one its ender failed keeps no_ender, with a row for it alone
// Planner PT5: a hand-in whose ender is away (away(quest): no living ender at its spawn, a respawn pending, and not the
// third time in a row) did not fail either: its need closes and the quest is held out for the respawn. When every
// quest the end would fail is such a one (or bags-refused) the end is `ender_away`, with no row; a mix leaves the
// refused ones their no_ender
// WQ18b part 4: no_ender is said at the ender. A hand-in whose ender stands elsewhere in the order's field
// (elsewhere(quest): EnderElsewhere; the order looked at another NPC) did not fail either: its need closes, it gets no
// row and the quest stays for the route's next order. With none left the look found nothing where the bot stands: dry
template <typename BagsRefuse, typename Elsewhere, typename Away>
QuestOrderEnd NameEnd(QuestOrderRun& run, QuestOrderEnd end, BagsRefuse const& bagsRefuse, Elsewhere const& elsewhere,
                      Away const& away)
{
    if (end != QuestOrderEnd::NoEnder)
        return end;
    auto const close = [&run](std::uint32_t quest)
    {
        for (QuestOrderOpen& need : run.open)
            if (need.quest == quest && need.objective == QuestFields::HAND_IN)
                need.left = 0;
    };
    for (std::uint32_t const quest : NoEnderQuests(run))
        if (elsewhere(quest))
            close(quest);
    std::vector<std::uint32_t> const quests = NoEnderQuests(run);
    if (quests.empty())
        return QuestOrderEnd::Dry;
    std::size_t gone = 0;
    for (std::uint32_t const quest : quests)
    {
        if (bagsRefuse(quest))
            close(quest);
        else if (away(quest))
        {
            ++gone;
            close(quest);
        }
    }
    if (!NoEnderQuests(run).empty())
        return QuestOrderEnd::NoEnder;
    return gone > 0 ? QuestOrderEnd::EnderAway : QuestOrderEnd::Bags;
}

template <typename BagsRefuse, typename Elsewhere>
QuestOrderEnd NameEnd(QuestOrderRun& run, QuestOrderEnd end, BagsRefuse const& bagsRefuse, Elsewhere const& elsewhere)
{
    return NameEnd(run, end, bagsRefuse, elsewhere, [](std::uint32_t) { return false; });
}

template <typename BagsRefuse>
QuestOrderEnd NameEnd(QuestOrderRun& run, QuestOrderEnd end, BagsRefuse const& bagsRefuse)
{
    return NameEnd(run, end, bagsRefuse, [](std::uint32_t) { return false; });
}

// WQ18b: the order's own end behind a status end (the status door, NewRpgStatusEnd.cpp). The executor ends its order
// with the end's word and outcome (DoOrder); any other pair is something that took the bot over (an interlude, a
// switch, a test's order): the QuestOrder row counts that as replaced, and the route does not take it for the order's
// end (GoalApply::EndRouteOrder), so the order is given again
inline std::optional<QuestOrderEnd> OwnEnd(char const* word, StatusEnd::Outcome outcome)
{
    if (!word)
        return std::nullopt;
    for (QuestOrderEnd const own :
         {QuestOrderEnd::Done, QuestOrderEnd::Arrived, QuestOrderEnd::Time, QuestOrderEnd::Dry, QuestOrderEnd::Replaced,
          QuestOrderEnd::NoEnder, QuestOrderEnd::Bags, QuestOrderEnd::Danger, QuestOrderEnd::Stall,
          QuestOrderEnd::EnderAway})
        if (std::string_view(word) == QuestOrderEndName(own) && OutcomeOf(own) == outcome)
            return own;
    return std::nullopt;
}

// WQ18b part 3: a place an order at NPCs can walk to: an ender of a hand-in or a giver of a take, as the quest index
// has it (the spawn)
struct NpcSpot
{
    std::uint32_t quest{0};
    std::uint32_t objective{ORDER_HAND_IN};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    std::uint32_t spawn{0};  // questing-2 QS25a: the spawn's guid (AtPlace)
    bool isObject{false};
};

inline FieldKind SpotKind(NpcSpot const& spot) { return spot.isObject ? FieldKind::Object : FieldKind::Creature; }

// The NPC an order sends the bot to (WQ18b parts 3 and 4): the nearest spot of an expected hand-in that is still open,
// one of the order's place (AtPlace); with no hand-in open, the nearest of an expected take
// (the route counts the log's free slots after a stop's hand-ins). Whatever the order's word: an order at NPCs names
// the middle of its cell, where no NPC stands (lab13, 2026-11-25: 86 `hand_in:time` rows of 12 bots), and a field
// order's place can lie farther from its field's ender than the giver search reaches (part 4, the same lab: quest 313
// ready, its ender 122 yards from the place, `field:no_ender` twice and the quest abandoned). None: no such spot. The
// executor asks at the order's start and after each count of the log, so the bot goes from one NPC to the next (AimOf)
inline std::optional<std::size_t> NearestSpot(QuestOrder const& order, NodeView const& view,
                                              std::span<QuestOrderOpen const> open, std::span<NpcSpot const> spots,
                                              float x, float y)
{
    std::optional<std::size_t> best;
    float bestYards = 0.0f;
    for (std::size_t i = 0; i < spots.size(); ++i)
    {
        NpcSpot const& spot = spots[i];
        QuestOrderNeed const need{spot.quest, spot.objective, 0};
        if (std::find(order.expected.begin(), order.expected.end(), need) == order.expected.end() ||
            std::none_of(open.begin(), open.end(), [&spot](QuestOrderOpen const& one)
                         { return one.left && one.quest == spot.quest && one.objective == spot.objective; }))
            continue;
        if (!AtPlace(order, view, SpotKind(spot), spot.spawn, order.mapId, spot.x, spot.y))
            continue;
        float const yards = std::hypot(spot.x - x, spot.y - y);
        bool const handIn = spot.objective == ORDER_HAND_IN;
        bool const bestHandIn = best && spots[*best].objective == ORDER_HAND_IN;
        if (!best || (handIn && !bestHandIn) || (handIn == bestHandIn && yards < bestYards))
        {
            best = i;
            bestYards = yards;
        }
    }
    return best;
}

// Where an order walks (WQ18b part 4): to its NPC while NearestSpot has one, else to its place. None: an order at NPCs
// (word hand_in) with no spot left stays where it is, its place being the middle of its cell. A new aim is a new walk:
// the executor takes the arrival again there
struct OrderAim
{
    bool npc{false};  // an NPC's spot, where the bot stays beside it; else the order's place
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};  // an NPC's spawn height; the place's is the order's own (the executor's OrderPlace)
};

inline std::optional<OrderAim> AimOf(QuestOrder const& order, NodeView const& view,
                                     std::span<QuestOrderOpen const> open, std::span<NpcSpot const> spots, float x,
                                     float y)
{
    if (std::optional<std::size_t> const nearest = NearestSpot(order, view, open, spots, x, y))
        return OrderAim{true, spots[*nearest].x, spots[*nearest].y, spots[*nearest].z};
    if (order.word == QuestOrderWord::HandIn)
        return std::nullopt;
    return OrderAim{false, order.x, order.y, 0.0f};
}

constexpr float ENDER_YARDS = 20.0f;  // an ender this near the bot is one the order looked at (its arrival, its roam)

// WQ18b part 4: whether a ready quest's ender stands elsewhere: the order's place holds a spot of its hand-in
// (AtPlace) and the bot stands at none of them. Such a hand-in did not fail (NameEnd). One with no spot at the place
// has nowhere to walk to, so the look where the bot stands speaks for it, as before
inline bool EnderElsewhere(QuestOrder const& order, NodeView const& view, std::span<NpcSpot const> spots,
                           std::uint32_t quest, float x, float y)
{
    bool atPlace = false;
    for (NpcSpot const& spot : spots)
    {
        if (spot.quest != quest || spot.objective != ORDER_HAND_IN ||
            !AtPlace(order, view, SpotKind(spot), spot.spawn, order.mapId, spot.x, spot.y))
            continue;
        if (std::hypot(spot.x - x, spot.y - y) <= ENDER_YARDS)
            return false;
        atPlace = true;
    }
    return atPlace;
}

// WQ18c (WQ.44 item 2): the ends that give up the planned takes they leave open at the giver: the look found nothing
// to take (dry), the stay ran out (time) or a hand-in failed there (no_ender). A take-over (replaced) did not finish
// the order; done leaves none open; bags ends for the bot to make room and come back, its takes with it, and danger
// (QS16a) leaves them for a later visit, since the giver is not what the place refused
constexpr bool GivesUpTakes(QuestOrderEnd end)
{
    return end == QuestOrderEnd::Dry || end == QuestOrderEnd::Time || end == QuestOrderEnd::NoEnder;
}

// WQ18c: whether the bot stands at a giver of a quest (a spot of its take within the yards of an NPC the order looked
// at)
inline bool AtGiver(std::span<NpcSpot const> spots, std::uint32_t quest, float x, float y)
{
    return std::any_of(spots.begin(), spots.end(),
                       [quest, x, y](NpcSpot const& spot)
                       {
                           return spot.quest == quest && spot.objective == QuestFields::TAKE &&
                                  std::hypot(spot.x - x, spot.y - y) <= ENDER_YARDS;
                       });
}

// WQ18c (WQ.44 item 2): the planned takes an order's end gives up, one cannot_take give-up each, written in one place
// (QuestGiveUp::OrderEnded): the expected takes still open when an end that gives them up (GivesUpTakes) comes after
// the arrival, while the bot stands at the quest's giver (atGiver) and the take test still allows the quest
// (mayTake: a full log, a grey quest, one given up or one the game refuses, WQ41, is no refusal of the giver). A giver
// that does not offer the quest leaves the take open and the order ends there. Once per quest
template <typename AtGiverOf, typename MayTake>
std::vector<std::uint32_t> RefusedTakes(QuestOrderRun const& run, QuestOrderEnd end, AtGiverOf const& atGiver,
                                        MayTake const& mayTake)
{
    std::vector<std::uint32_t> quests;
    if (!GivesUpTakes(end) || !run.arrivedAt)
        return quests;
    for (QuestOrderNeed const& expected : run.order.expected)
    {
        if (expected.objective != QuestFields::TAKE ||
            std::find(quests.begin(), quests.end(), expected.quest) != quests.end() ||
            std::none_of(run.open.begin(), run.open.end(), [&expected](QuestOrderOpen const& need)
                         { return need.left && need.quest == expected.quest && need.objective == QuestFields::TAKE; }))
            continue;
        if (atGiver(expected.quest) && mayTake(expected.quest))
            quests.push_back(expected.quest);
    }
    return quests;
}

// A field order at a node (the test order `route field`): the node's point and its height are the place, the point's
// square the row's cell, the expected needs those ExpectHandIns and Expect find at the node (hand-ins first); done when
// they are, else the stay's minutes. Node 0: at the point, nothing expected. The caller sets the walk
inline QuestOrder FieldOrder(NodeView const& view, std::span<QuestFields::Need const> needs, std::uint32_t mapId,
                             std::uint32_t node, float x, float y, float z, float minutes)
{
    QuestOrder order;
    order.word = QuestOrderWord::Field;
    order.end = QuestOrderEnd::Done;
    order.mapId = mapId;
    order.x = x;
    order.y = y;
    order.z = z;
    order.node = node;
    order.cell = FieldCellKeyAt(mapId, x, y);
    order.expected = ExpectHandIns(view, needs, node);
    std::vector<QuestOrderNeed> const objectives = Expect(view, needs, node);
    order.expected.insert(order.expected.end(), objectives.begin(), objectives.end());
    order.minutes = minutes;
    return order;
}

// WQ20: a way to a point with its height (the test order `route way`): nothing expected, the end its arrival, the
// allowance in yards for what the bot's log needs on the way (OnOrder). The caller sets the walk
inline QuestOrder WayOrder(std::uint32_t mapId, float x, float y, float z, float allowance)
{
    QuestOrder order;
    order.word = QuestOrderWord::Way;
    order.end = QuestOrderEnd::Arrived;
    order.mapId = mapId;
    order.x = x;
    order.y = y;
    order.z = z;
    order.cell = FieldCellKeyAt(mapId, x, y);
    order.allowanceYards = std::max(allowance, 0.0f);
    order.minutes = WAY_MINUTES;
    return order;
}

// A quest's progress counted again: the rise since its mark is credits (returned and kept as gained); a fall (the
// quest left the log, its counts reset) only moves the mark
inline std::uint32_t Note(std::vector<QuestOrderMark>& marks, std::uint32_t quest, std::uint32_t progress)
{
    auto it =
        std::find_if(marks.begin(), marks.end(), [quest](QuestOrderMark const& mark) { return mark.quest == quest; });
    if (it == marks.end())
    {
        marks.push_back({quest, progress, 0});
        return 0;
    }
    std::uint32_t const rise = progress > it->progress ? progress - it->progress : 0;
    it->progress = progress;
    it->gained += rise;
    return rise;
}

// How many quests the order's credits belong to
inline std::uint32_t QuestsCredited(std::span<QuestOrderMark const> marks)
{
    return static_cast<std::uint32_t>(
        std::count_if(marks.begin(), marks.end(), [](QuestOrderMark const& mark) { return mark.gained > 0; }));
}

// Questing classic QC8 (QC.4): the field quests of the bot's own that the order's place is for, each once
inline std::vector<std::uint32_t> PlaceQuests(QuestOrder const& order)
{
    std::vector<std::uint32_t> quests;
    for (QuestOrderNeed const& need : order.expected)
        if (need.objective != QuestFields::HAND_IN && need.objective != QuestFields::TAKE && !HelpNeed(need) &&
            std::find(quests.begin(), quests.end(), need.quest) == quests.end())
            quests.push_back(need.quest);
    return quests;
}

inline std::uint32_t GainedOf(std::span<QuestOrderMark const> marks, std::uint32_t quest)
{
    auto const mark =
        std::find_if(marks.begin(), marks.end(), [quest](QuestOrderMark const& one) { return one.quest == quest; });
    return mark == marks.end() ? 0 : mark->gained;
}

// A walk to a target of the quest, or to the order's place for it, was given up at a creature
inline void NoteShut(QuestOrderRun& run, std::uint32_t quest)
{
    std::erase_if(run.shutQuests, [quest](QuestOrderShut const& shut) { return shut.quest == quest; });
    run.shutQuests.push_back({quest, GainedOf(run.marks, quest)});
}

// The quests so noted that earned nothing since: a credit shows that the bot reaches targets of it
inline std::vector<std::uint32_t> ShutQuests(QuestOrderRun const& run)
{
    std::vector<std::uint32_t> quests;
    for (QuestOrderShut const& shut : run.shutQuests)
        if (GainedOf(run.marks, shut.quest) == shut.gained)
            quests.push_back(shut.quest);
    return quests;
}

// The QuestOrder row's amount: place credits, way credits and minutes (12 bits each, capped) and the place's cell
// (10 bits a coordinate, two's complement), then (questing-3 QT13) the plans' bits (ORDER_KEPT_FIRST,
// ORDER_KEPT_WORKING, ORDER_ROUTE_REPLACED) at bit 56 and (consolidation-4 CN25b) why the order ended short of its
// own end at bits 59-62 (QuestOrderWhy; 0: its own end); never negative
inline std::int64_t RowAmount(std::uint32_t placeCredits, std::uint32_t wayCredits, std::uint32_t minutes,
                              std::uint64_t cell, std::uint8_t plans = 0, QuestOrderWhy why = QuestOrderWhy::None)
{
    auto const count = [](std::uint32_t n) { return static_cast<std::uint64_t>(std::min(n, ROW_COUNT_MAX)); };
    auto const coordinate = [](std::int32_t c)
    { return static_cast<std::uint64_t>(static_cast<std::uint32_t>(c)) & ROW_CELL_MASK; };
    constexpr std::uint64_t PLAN_BITS = ORDER_KEPT_FIRST | ORDER_KEPT_WORKING | ORDER_ROUTE_REPLACED;
    return static_cast<std::int64_t>(count(placeCredits) | count(wayCredits) << 12 | count(minutes) << 24 |
                                     coordinate(FieldCellXOf(cell)) << 36 | coordinate(FieldCellYOf(cell)) << 46 |
                                     (plans & PLAN_BITS) << 56 | (static_cast<std::uint64_t>(why) & 0xF) << 59);
}

// WQ38: the QuestStall row's amount: the stall sum's whole minutes (12 bits, capped) and the order's cell (10 bits a
// coordinate, two's complement, as RowAmount's), minutes | x << 12 | y << 22; never negative
inline std::int64_t StallRowAmount(std::uint32_t minutes, std::uint64_t cell)
{
    auto const coordinate = [](std::int32_t c)
    { return static_cast<std::uint64_t>(static_cast<std::uint32_t>(c)) & ROW_CELL_MASK; };
    return static_cast<std::int64_t>(static_cast<std::uint64_t>(std::min(minutes, ROW_COUNT_MAX)) |
                                     coordinate(FieldCellXOf(cell)) << 12 | coordinate(FieldCellYOf(cell)) << 22);
}

// The QuestOrder row's source: the order's word and its end, "field:done"
inline char const* RowSource(QuestOrderWord word, QuestOrderEnd end)
{
    static constexpr char const* SOURCES[3][10] = {
        {"field:done", "field:arrived", "field:time", "field:dry", "field:replaced", "field:no_ender", "field:bags",
         "field:danger", "field:stall_net", "field:ender_away"},
        {"hand_in:done", "hand_in:arrived", "hand_in:time", "hand_in:dry", "hand_in:replaced", "hand_in:no_ender",
         "hand_in:bags", "hand_in:danger", "hand_in:stall_net", "hand_in:ender_away"},
        {"way:done", "way:arrived", "way:time", "way:dry", "way:replaced", "way:no_ender", "way:bags", "way:danger",
         "way:stall_net", "way:ender_away"}};
    std::size_t const w = std::min<std::size_t>(static_cast<std::size_t>(word), 2);
    std::size_t const e = std::min<std::size_t>(static_cast<std::size_t>(end), 9);
    return SOURCES[w][e];
}

struct RowEnding
{
    char const* source;
    QuestOrderWhy why;
};

// CN25b: the row's source and reason. An end `replaced` tells three endings apart: a newer plan's (`replaced`: the
// run is marked, `why` names its test), the group's stop over (`stop_over`: that plan's share begins elsewhere) and
// another status taking the bot (`taken`: not marked; `interrupted` by a start over it, else a failed walk). Every
// other end keeps RowSource and has no reason
inline RowEnding RowEndingOf(QuestOrderWord word, QuestOrderEnd end, bool marked, QuestOrderWhy why, bool interrupted)
{
    static constexpr char const* TAKEN[3] = {"field:taken", "hand_in:taken", "way:taken"};
    static constexpr char const* STOP_OVER[3] = {"field:stop_over", "hand_in:stop_over", "way:stop_over"};
    if (end != QuestOrderEnd::Replaced)
        return {RowSource(word, end), QuestOrderWhy::None};
    std::size_t const w = std::min<std::size_t>(static_cast<std::size_t>(word), 2);
    if (!marked)
        return {TAKEN[w], interrupted ? QuestOrderWhy::Switch : QuestOrderWhy::WalkFailed};
    if (why == QuestOrderWhy::Visit || why == QuestOrderWhy::StopMoved)
        return {STOP_OVER[w], why};
    return {RowSource(word, end), why};
}

// Groups-guilds WS17e (plan 3.11 point 2, WS.49): the one point a quest group works a stop around, the board entry's
// (under its mutex; plain data). Unset until the first member arrives, cleared with the stop. A member marks it busy
// while it holds a target, fights or loots there, renewing the mark each look; the spot moves only while no mark is
// live (Idle). A mark lapses by Release (its member left the stop, died or went away) or SPOT_BUSY_MS after its last
// renewal, so a member that vanishes holds the spot up no longer than that
constexpr std::size_t SPOT_MARKS = 4;  // WS.3: a quest group is at most four
constexpr std::uint32_t SPOT_BUSY_MS = 30000;

struct SpotMark
{
    std::uint64_t guid{0};  // 0: free
    std::uint32_t stampMs{0};
};

// Groups-guilds WS19e (WS.71): a node of the held stop's place as the spot sees it. The caller lists the nodes of the
// present members' open needs of the stop's quests (NodeRoute::NodesOfNeed), each at its graph point
struct PlaceNode
{
    std::uint32_t node{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    bool needed{false};      // a present member has an open need there
    std::uint32_t quest{0};  // that need's quest; a node that several quests need is listed once for each
};

// A node of the place the group saw empty, until its respawn (getMSTime's clock)
struct EmptyNote
{
    std::uint32_t node{0};
    std::uint32_t untilMs{0};

    bool Live(std::uint32_t nowMs) const { return static_cast<std::int32_t>(untilMs - nowMs) > 0; }
};

struct Spot
{
    bool set{false};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};  // round 10: the height of the point a member stood at or took at, which every member walks to
    std::uint32_t node{0};  // the held stop's: a move on to another node of its place keeps it
    std::array<SpotMark, SPOT_MARKS> busy{};
    std::uint32_t at{0};           // WS19e: the node of the place the spot stands at (the stop's until it moves on)
    std::vector<EmptyNote> empty;  // the nodes of the place the group saw empty, each until its respawn

    // A member arrived at the stop at `stopNode`, standing at x, y: the first sets the spot there. A spot of another
    // stop gives way (the board clears it with its stop; this keeps a stale one from leading)
    void Arrive(std::uint32_t stopNode, float atX, float atY, float atZ)
    {
        if (set && node == stopNode)
            return;
        *this = Spot{};
        set = true;
        node = stopNode;
        at = stopNode;
        x = atX;
        y = atY;
        z = atZ;
    }

    // The group saw `place` empty and its respawn is still ahead
    bool SeenEmpty(std::uint32_t place, std::uint32_t nowMs) const
    {
        return std::any_of(empty.begin(), empty.end(),
                           [place, nowMs](EmptyNote const& note) { return note.node == place && note.Live(nowMs); });
    }

    // A look saw these nodes empty. A note still running keeps its time; notes past their respawn give way
    void NoteEmpty(std::span<EmptyNote const> seen, std::uint32_t nowMs)
    {
        std::erase_if(empty, [nowMs](EmptyNote const& note) { return !note.Live(nowMs); });
        for (EmptyNote const& note : seen)
            if (note.node && note.Live(nowMs) && !SeenEmpty(note.node, nowMs))
                empty.push_back(note);
    }

    // WS19e: the spot moves on to the next node of the place (SpotWord::Next); the marks stay (the spot was idle)
    void MoveOn(PlaceNode const& next)
    {
        set = true;
        at = next.node;
        x = next.x;
        y = next.y;
        z = next.z;
    }

    // The member holds a target, fights or loots at the spot (getMSTime's clock); the oldest mark gives way when all
    // are taken
    void Busy(std::uint64_t guid, std::uint32_t nowMs)
    {
        if (!guid)
            return;
        SpotMark* slot = nullptr;
        for (SpotMark& mark : busy)
            if (mark.guid == guid)
                slot = &mark;
        for (SpotMark& mark : busy)
            if (!slot && !mark.guid)
                slot = &mark;
        if (!slot)
            slot = &*std::max_element(busy.begin(), busy.end(), [nowMs](SpotMark const& a, SpotMark const& b)
                                      { return nowMs - a.stampMs < nowMs - b.stampMs; });
        *slot = {guid, nowMs};
    }

    void Release(std::uint64_t guid)
    {
        for (SpotMark& mark : busy)
            if (mark.guid == guid)
                mark = {};
    }

    // No member's mark is live: the spot may move
    bool Idle(std::uint32_t nowMs) const
    {
        return std::none_of(busy.begin(), busy.end(),
                            [nowMs](SpotMark const& mark) { return mark.guid && nowMs - mark.stampMs < SPOT_BUSY_MS; });
    }

    void MoveTo(float toX, float toY, float toZ)
    {
        set = true;
        x = toX;
        y = toY;
        z = toZ;
    }

    void Clear() { *this = Spot{}; }
};

enum class SpotWord : std::uint8_t
{
    Take,  // the look picks among the candidates within helpYards of the spot (the others are dropped)
    Walk,  // none there, the member farther off: it walks to the spot (x, y)
    Move,  // none there, the member at the spot and the spot idle: the look picks among all and the spot moves there
    Stay,  // none there and the spot busy, or no candidate at all: the member stands
    // WS19e (WS.71), only with the place given: no candidate at all, the member at the spot and the spot idle
    Next,  // the spot moves on to the place's next node (x, y, z; node): Spot::MoveOn
    Wait   // no node left to move on to: the group waits as a lone bot does (QuestAside's rule at its stop)
};

struct SpotChoice
{
    SpotWord word{SpotWord::Stay};
    float x{0.0f};  // the spot, where Walk goes; Next's node point
    float y{0.0f};
    float z{0.0f};          // Next's
    std::uint32_t node{0};  // Next's
};

// WS19e (WS.71): the place's next node for a spot whose look found nothing: the nearest to the spot (ties by the lower
// id) that a present member needs, other than the one it stands at, and that the group has not seen empty since its
// respawn. None: every such node is noted
inline std::optional<PlaceNode> NextNode(Spot const& spot, std::span<PlaceNode const> place, std::uint32_t nowMs)
{
    PlaceNode const* best = nullptr;
    float bestYards = 0.0f;
    for (PlaceNode const& candidate : place)
    {
        if (!candidate.needed || !candidate.node || candidate.node == spot.at || spot.SeenEmpty(candidate.node, nowMs))
            continue;
        float const yards = std::hypot(candidate.x - spot.x, candidate.y - spot.y);
        if (best && (yards > bestYards || (yards == bestYards && candidate.node >= best->node)))
            continue;
        best = &candidate;
        bestYards = yards;
    }
    if (!best)
        return std::nullopt;
    return *best;
}

// WS17e (WS.49): the one owner of what a member's look at a quest group's stop takes. A creature or object counts only
// within `helpYards` (awareness's) of the spot; with none there the member farther off walks to it, the member at it
// moves the spot to the look's pick when the spot is idle (`idle`: Spot::Idle), and stands otherwise. An unset spot
// (no member arrived) is set by the look's pick: Move. Givers and hand-ins ask no spot. WS19e (WS.71): given the
// place's nodes, a look with nothing at all at an idle spot moves on to the next node (Next) or waits (Wait); without
// them it stands, as before
inline SpotChoice SpotAnswer(std::vector<Candidate>& candidates, Spot const& spot, float x, float y, bool idle,
                             float helpYards, std::span<PlaceNode const> place = {}, std::uint32_t nowMs = 0)
{
    if (!spot.set)
        return {candidates.empty() ? SpotWord::Stay : SpotWord::Move, x, y};
    auto const within = [&spot, helpYards](Candidate const& candidate)
    { return std::hypot(candidate.x - spot.x, candidate.y - spot.y) <= helpYards; };
    if (std::any_of(candidates.begin(), candidates.end(), within))
    {
        std::erase_if(candidates, [&within](Candidate const& candidate) { return !within(candidate); });
        return {SpotWord::Take, spot.x, spot.y};
    }
    if (std::hypot(x - spot.x, y - spot.y) > helpYards)
        return {SpotWord::Walk, spot.x, spot.y};
    if (!idle || !candidates.empty() || place.empty())
        return {idle && !candidates.empty() ? SpotWord::Move : SpotWord::Stay, spot.x, spot.y};
    std::optional<PlaceNode> const next = NextNode(spot, place, nowMs);
    if (!next)
        return {SpotWord::Wait, spot.x, spot.y, spot.z};
    return {SpotWord::Next, next->x, next->y, next->z, next->node};
}

// Planner-10 PK1 (PK.1): the nodes of `place` that a look from (x, y) which found nothing saw empty: those within its
// reach, nearest first, the lower id at a tie. No sight line is asked, since the look asks none (SeesEmpty): with one,
// the trees of a camp hid nodes 50 yd off whose targets the look had asked for, and the group went to each
inline std::vector<PlaceNode> EmptiedByLook(std::span<PlaceNode const> place, float x, float y, float reachYards)
{
    std::vector<std::pair<float, PlaceNode>> seen;
    for (PlaceNode const& one : place)
    {
        float const yards = std::hypot(one.x - x, one.y - y);
        if (yards <= reachYards)
            seen.emplace_back(yards, one);
    }
    std::sort(seen.begin(), seen.end(),
              [](auto const& a, auto const& b)
              {
                  return std::tie(a.first, a.second.node, a.second.quest) <
                         std::tie(b.first, b.second.node, b.second.quest);
              });
    std::vector<PlaceNode> nearest;
    for (auto const& [yards, one] : seen)
        nearest.push_back(one);
    return nearest;
}

// PK1: a member's look at the idle spot that found nothing and saw `seen` empty: the answer over the place with those
// nodes noted. Next moves the spot on; Next and Wait keep the notes, any other answer leaves the spot as it was
inline SpotChoice EmptyLookAt(Spot& spot, std::span<EmptyNote const> seen, std::span<PlaceNode const> place, float x,
                              float y, float helpYards, std::uint32_t nowMs)
{
    Spot after = spot;
    after.NoteEmpty(seen, nowMs);
    std::vector<Candidate> none;
    SpotChoice const choice = SpotAnswer(none, after, x, y, after.Idle(nowMs), helpYards, place, nowMs);
    if (choice.word == SpotWord::Next)
        after.MoveOn({choice.node, choice.x, choice.y, choice.z, true});
    if (choice.word == SpotWord::Next || choice.word == SpotWord::Wait)
        spot = std::move(after);
    return choice;
}

// Groups GR26a (GR.27): whether a walk towards the group's spot still serves. Its end lies `endToSpot` yards from the
// spot, the member `memberToSpot` from the spot and `memberToEnd` from the end (all 2D). At its end (within `reach` of
// it) but not yet at the spot, it serves only when the end is the spot itself: the member walks on to where the spot is
// by then. Before that it serves while the end lies within `reach` of the spot or nearer to it than the member stands.
// `memberToSpot` 0 asks about a walk that was never one to the spot: only an end within `reach` of the spot serves
inline bool SpotWalkServes(float endToSpot, float memberToSpot, float memberToEnd, float reach)
{
    if (memberToEnd <= reach && memberToSpot > reach)
        return endToSpot <= 1.0f;
    return endToSpot <= reach || endToSpot < memberToSpot;
}

// WS17f round 9: a spot answer that holds the member (Stay at the spot, or Walk to it) ends the order's own trip
// (`tripHeld`: the member's status holds one) unless it is a Walk the trip still serves (SpotWalkServes). The trip's
// follower steps it between looks, so a trip left running carries the member past the spot (run 8: a lead's party
// wait at the spot while its order's trip walked it on to the elite)
inline bool SpotEndsTrip(SpotWord word, bool tripHeld, float endToSpot, float memberToSpot, float memberToEnd,
                         float reach)
{
    return tripHeld && (word == SpotWord::Stay ||
                        (word == SpotWord::Walk && !SpotWalkServes(endToSpot, memberToSpot, memberToEnd, reach)));
}
}  // namespace QuestFieldExec
}  // namespace Planner

#endif
