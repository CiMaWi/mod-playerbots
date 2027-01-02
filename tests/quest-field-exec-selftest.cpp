/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the executor on an order (questing WQ19a, QuestFieldExec.h over QuestOrderTypes.h's QuestOrderRun):
// generated orders and logs over made-up maps (the seed is printed; argv[1] replays it, argv[2] traces that order),
// each ticked every 2 s with generated candidates and credits and checked against the step's invariants by the
// harness's own rules, plus hand-built cases shaped as the three matrix cases (field-two, field-dry, field-above).
// WQ19b: hand-ins at the order's place (an ender in the field is expected; the order ends done once they are handed
// in, no_ender after the look time without them, one failure row per expected quest left), cases shaped as handin-two
// and turnin-object.
// WQ20: on the way (Detour, OnOrder): before the arrival a field order with an allowance and a way (WayOrder) take
// what lies within the allowance on the way, generated walks from 150 to 600 yards off; cases shaped as way-kill,
// way-far and way-trip.
// WQ33: the bound on a need whose targets give the bot no stand point (StandRefused, CloseNeed, CarryRefusals):
// a model of the look and the hold over hand-built fields, against the rules and against mutants that remove them.
// WQ38: the stall sum and its rows (QuestFailRows.h): hand cases on the rule's edges and generated timelines checked
// against the harness's own count; the abandon's done share and the two rows' amounts.
// Questing-2 QS25a: the member test on nodes (AtPlace): generated worlds plant node targets (members by spawn guid,
// some beyond the reach, some held out, nodes that overlap; area triggers) and the harness's own rule decides what an
// order takes and expects; the hand case node-members holds the exit's cases.
// Questing-3 QT29 (QT.12, QT.15): an arrived field order takes every target on its map, whichever node holds it
// (OnOrder, OffPlace): the generated orders check it against the harness's rule and that every order still ends; the
// hand case seen-targets holds the exit's cases, the working order (Working) and the quest named once when it turns
// ready (TurnedReady). One owner of the next fight (ChoosesFights): the generated orders check it each tick against
// the harness's rule; the hand case fight-owner ticks grind and the executor by the engine's rank over a dense field
// (the live case's two faults as its mutants) and shows the order's ends reached with no target, on a wait and on a
// stay.
// Logic cost LH17 (LG.6): a sitting bot's named check (QuestOrderWait.h) against the regular poll, on hand and
// generated orders over uneven updates: the same decisions at the same times, and every mutant differs.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Bot /I src/Mgr/Travel /I src/Ai/Awareness
//       tests/quest-field-exec-selftest.cpp

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <map>
#include <numbers>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "OrderDangerRules.h"
#include "PursuitRules.h"
#include "QuestAway.h"
#include "QuestFailRows.h"
#include "QuestFieldExec.h"
#include "QuestOrderWait.h"
#include "RestClock.h"

using namespace Planner;
using namespace Planner::QuestFields;
namespace X = Planner::QuestFieldExec;

namespace
{
constexpr std::uint32_t DEFAULT_SEED = 20261125;
constexpr std::size_t ORDERS = 600;
constexpr std::size_t NO_ORDER = static_cast<std::size_t>(-1);
constexpr std::uint32_t TICK_MS = 2000;  // the executor's scan
constexpr float NOWHERE_YARDS = 1.0e9f;  // a bot far from its order's aim
constexpr std::uint32_t MS_PER_MINUTE = 60 * 1000;
constexpr std::uint32_t MAP_A = 0;
constexpr std::uint32_t MAP_B = 1;
constexpr std::int32_t CELL_LOW = -6;  // the made-up maps span cells -6 to 5: a cell border and negative coordinates
constexpr std::int32_t CELL_HIGH = 5;
constexpr std::uint32_t FIRST_CREATURE = 100;
constexpr std::uint32_t CREATURES = 20;
constexpr std::uint32_t UNSPAWNED = 5;  // entries past the spawned ones: a source no spawn places
constexpr std::uint32_t FIRST_OBJECT = 500;
constexpr std::uint32_t OBJECTS = 8;
constexpr std::uint32_t FIRST_QUEST = 10;
constexpr int NEVER = -1;
constexpr std::uint32_t NODE_A = 1000;  // the order's node in the hand cases and the generated worlds
constexpr std::uint32_t NODE_B = 1001;
constexpr std::uint32_t OTHER_NODES = 3;  // a generated world's nodes beside the order's
constexpr float NODE_SPREAD = 150.0f;     // their points round the order's point
constexpr float HELD_YARDS = 130.0f;      // a generated node holds a spawn up to this far from its point
constexpr std::uint32_t FIRST_TRIGGER = 7000;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

// One invariant over every generated order: the first violation names its order so it replays alone
struct Invariant
{
    explicit Invariant(char const* text) : name(text) {}

    char const* name;
    std::uint32_t checked{0};
    std::uint32_t broken{0};
    std::size_t firstOrder{0};
    std::string firstWhat;

    void Note(bool ok, std::size_t order, std::string const& what)
    {
        ++checked;
        if (ok)
            return;
        if (!broken++)
        {
            firstOrder = order;
            firstWhat = what;
        }
    }
};

void Report(Invariant const& invariant)
{
    std::printf("  %7u  %s\n", invariant.checked, invariant.name);
    Check(invariant.checked > 0, std::string(invariant.name) + ": never exercised");
    Check(invariant.broken == 0, std::string(invariant.name) + ": " + std::to_string(invariant.broken) + " of " +
                                     std::to_string(invariant.checked) + " broken, first in order " +
                                     std::to_string(invariant.firstOrder) + " (" + invariant.firstWhat + ")");
}

struct Gen
{
    std::mt19937 random;

    int Int(int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); }
    float Real(float low, float high) { return std::uniform_real_distribution<float>(low, high)(random); }
    bool Chance(float p) { return Real(0.0f, 1.0f) < p; }
};

FieldSpawn MakeSpawn(FieldKind kind, std::uint32_t entry, std::uint32_t mapId, float x, float y)
{
    FieldSpawn spawn;
    spawn.kind = kind;
    spawn.entry = entry;
    spawn.mapId = mapId;
    spawn.x = x;
    spawn.y = y;
    spawn.respawnSecs = 300;
    return spawn;
}

Need MakeNeed(std::uint32_t quest, std::uint32_t objective, NeedKind kind, std::vector<NeedSource> sources,
              std::uint32_t left)
{
    Need need;
    need.quest = quest;
    need.objective = objective;
    need.kind = kind;
    need.sources = std::move(sources);
    need.left = left;
    return need;
}

// The harness's own rules, written apart from QuestFieldExec.h
std::int32_t CellOf(float coordinate) { return static_cast<std::int32_t>(std::floor(coordinate / 100.0f)); }

double Yards(double ax, double ay, double bx, double by) { return std::hypot(bx - ax, by - ay); }

// Questing-2 QS25a: the harness's planted node targets, the members by (node, kind, spawn guid), and its own membership
// rule: on an order at a node a member, or a target without a spawn within the reach of the point; at no node or
// without a dataset (members null) any target within the reach
using Members = std::set<std::tuple<std::uint32_t, FieldKind, std::uint32_t>>;
using Triggers = std::set<std::pair<std::uint32_t, std::uint32_t>>;  // (node, area trigger)
constexpr float REACH = 100.0f;
constexpr std::uint16_t WALKED_YARDS = 60;  // a member's walked yards (the rules do not read them)
static_assert(X::REACH_YARDS == REACH);
X::NodeView const NO_NODES = X::ViewOf(nullptr);

bool ByReach(QuestOrder const& order, Members const* members, std::uint32_t spawn)
{
    return !order.node || !members || !spawn;
}

bool HarnessAtPlace(QuestOrder const& order, Members const* members, FieldKind kind, std::uint32_t spawn,
                    std::uint32_t mapId, float x, float y)
{
    if (mapId != order.mapId)
        return false;
    if (!ByReach(order, members, spawn))
        return members->count({order.node, kind, spawn}) > 0;
    return Yards(x, y, order.x, order.y) <= REACH;
}

// The node targets of the planted members and area triggers over the spawns, as the server builds them
NodeTargets Plant(std::vector<FieldSpawn> const& spawns, Members const& members, Triggers const& triggers = {})
{
    std::vector<NodeTargetRow> rows;
    for (auto const& [node, kind, spawn] : members)
        rows.push_back({node, static_cast<std::uint8_t>(kind), spawn, WALKED_YARDS});
    for (auto const& [node, trigger] : triggers)
        rows.push_back({node, static_cast<std::uint8_t>(NodeTargetKind::AreaTrigger), trigger, WALKED_YARDS});
    NodeTargetBuildRow build;
    build.build = "test";
    build.reachYards = static_cast<std::uint16_t>(REACH);
    return NodeTargets::Build(build, rows, spawns);
}

// The spawns numbered 1, 2, ... as their guids
std::vector<FieldSpawn> Numbered(std::vector<FieldSpawn> spawns)
{
    for (std::size_t at = 0; at < spawns.size(); ++at)
        spawns[at].guid = static_cast<std::uint32_t>(at + 1);
    return spawns;
}

// The node holds these spawns (by index)
void Hold(Members& members, std::uint32_t node, std::vector<FieldSpawn> const& spawns,
          std::initializer_list<std::size_t> at)
{
    for (std::size_t const i : at)
        members.insert({node, spawns[i].kind, spawns[i].guid});
}

// QS16a: the harness's awareness, a creature's answer by its guid (seven in ten taken, two left, one not in the
// picture); objects are never asked
TargetJudgement Verdict(std::uint64_t guid)
{
    switch (guid % 10)
    {
        case 7:
        case 8:
            return TargetJudgement::Left;
        case 9:
            return TargetJudgement::Unknown;
        default:
            return TargetJudgement::Take;
    }
}

bool HarnessTake(X::Candidate const& candidate)
{
    return candidate.kind == FieldKind::Object || Verdict(candidate.guid) == TargetJudgement::Take;
}

bool HarnessOpen(std::vector<QuestOrderOpen> const& open, std::uint32_t need)
{
    return need < open.size() && open[need].left > 0;
}

// How much longer the walk to the place is by the point than straight there, in straight yards
double HarnessExtra(QuestOrder const& order, X::PickAsk const& ask, float x, float y)
{
    return Yards(ask.x, ask.y, x, y) + Yards(x, y, order.x, order.y) - Yards(ask.x, ask.y, order.x, order.y);
}

// Whether the order takes a target: an arrived field order any on its map (QT29); else one of its place, or before
// the arrival within the allowance on the way
bool HarnessOnOrder(QuestOrder const& order, Members const* members, X::PickAsk const& ask, FieldKind kind,
                    std::uint32_t spawn, std::uint32_t mapId, float x, float y)
{
    if (order.word == QuestOrderWord::Field && !ask.onWay)
        return mapId == order.mapId;
    return HarnessAtPlace(order, members, kind, spawn, mapId, x, y) ||
           (ask.onWay && order.allowanceYards > 0.0f && mapId == order.mapId &&
            HarnessExtra(order, ask, x, y) <= order.allowanceYards);
}

// A point too near the allowance's edge, or the reach's where the reach decides, for the harness's doubles and the
// rule's floats to agree on
bool Ambiguous(QuestOrder const& order, Members const* members, X::PickAsk const& ask, std::uint32_t spawn,
               std::uint32_t mapId, float x, float y)
{
    if (mapId != order.mapId)
        return false;
    return (ask.onWay && order.allowanceYards > 0.0f &&
            std::abs(HarnessExtra(order, ask, x, y) - order.allowanceYards) < 0.05) ||
           (ByReach(order, members, spawn) && std::abs(Yards(x, y, order.x, order.y) - REACH) < 0.05);
}

bool HarnessTakes(X::Candidate const& candidate, std::vector<QuestOrderOpen> const& open, QuestOrder const& order,
                  Members const* members, X::PickAsk const& ask)
{
    return HarnessOpen(open, candidate.need) && HarnessTake(candidate) &&
           HarnessOnOrder(order, members, ask, candidate.kind, candidate.spawn, candidate.mapId, candidate.x,
                          candidate.y);
}

// Whether an expected hand-in is open by the harness's own account: its quest not handed in
bool HarnessHandInOpen(QuestOrder const& order, std::set<std::uint32_t> const& handedIn)
{
    for (QuestOrderNeed const& expected : order.expected)
        if (expected.objective == HAND_IN && !handedIn.count(expected.quest))
            return true;
    return false;
}

// Whether an expected need is open: an objective by its count, a hand-in by the harness's own account
bool HarnessExpectedOpen(QuestOrder const& order, std::vector<QuestOrderOpen> const& open,
                         std::set<std::uint32_t> const& handedIn)
{
    for (QuestOrderNeed const& expected : order.expected)
        for (QuestOrderOpen const& need : open)
            if (expected.objective != HAND_IN && need.quest == expected.quest && need.objective == expected.objective &&
                need.left > 0)
                return true;
    return HarnessHandInOpen(order, handedIn);
}

struct Unpacked
{
    std::uint32_t placeCredits{0};
    std::uint32_t wayCredits{0};
    std::uint32_t minutes{0};
    std::int32_t cellX{0};
    std::int32_t cellY{0};
    std::uint32_t why{0};
};

std::int32_t SignedTen(std::int64_t bits)
{
    bits &= 0x3FF;
    return static_cast<std::int32_t>(bits >= 0x200 ? bits - 0x400 : bits);
}

Unpacked Unpack(std::int64_t amount)
{
    Unpacked u;
    u.placeCredits = static_cast<std::uint32_t>(amount & 0xFFF);
    u.wayCredits = static_cast<std::uint32_t>((amount >> 12) & 0xFFF);
    u.minutes = static_cast<std::uint32_t>((amount >> 24) & 0xFFF);
    u.cellX = SignedTen(amount >> 36);
    u.cellY = SignedTen(amount >> 46);
    u.why = static_cast<std::uint32_t>((amount >> 59) & 0xF);
    return u;
}

struct World
{
    std::vector<FieldSpawn> spawns;
    Members members;  // planted
    Triggers triggers;
    std::map<std::pair<FieldKind, std::uint32_t>, std::set<std::uint32_t>> nodesOfEntry;  // of the members
    NodeTargets targets;
    bool dataset{true};  // without: the rules see no targets
    std::vector<Need> needs;
    std::uint32_t mapId{MAP_A};
    std::uint32_t node{0};  // the order's node, its point (x, y); 0: an order at the point
    float x{0.0f};
    float y{0.0f};
    int level{1};
    std::vector<std::size_t> near;  // the spawns on the order's map within the candidates' square round the point
};

X::NodeView ViewOf(World const& w) { return X::ViewOf(w.dataset ? &w.targets : nullptr); }

Members const* MembersOf(World const& w) { return w.dataset ? &w.members : nullptr; }

// Whether a need is one the harness expects at the order's node: an open objective or a ready quest's hand-in (no
// take, no wide need) with a source (a hand-in's ender) of which the node holds a spawn; only when no node holds a
// spawn of any source, the node holding one of its places' area triggers
bool HarnessExpects(World const& w, Need const& need)
{
    if (need.objective == TAKE || !need.left || need.wide || !w.node || !w.dataset)
        return false;
    std::set<std::uint32_t> nodes;
    for (NeedSource const& source : need.sources)
        if (auto const it = w.nodesOfEntry.find({source.kind, source.entry}); it != w.nodesOfEntry.end())
            nodes.insert(it->second.begin(), it->second.end());
    if (nodes.empty())
        for (NeedPlace const& place : need.places)
            for (auto const& [node, trigger] : w.triggers)
                if (place.trigger && trigger == place.trigger)
                    nodes.insert(node);
    return nodes.count(w.node) > 0;
}

// A made-up map (creatures around their homes, objects, a few entries never spawned), a log's needs (open and closed
// objectives, hand-ins and takes, sources spawned or not) and a bot; the order's point at a spawn in most worlds.
// QS25a: the order's node at its point and a few nodes round it hold the spawns near their points (some beyond the
// reach, some held out, overlapping); some needs have an area trigger a node holds, a few are wide; a few orders name
// no node, a few worlds have no dataset
World Generate(Gen& gen)
{
    World w;
    w.level = gen.Int(1, 60);
    std::vector<std::pair<std::int32_t, std::int32_t>> homes(CREATURES + OBJECTS);
    for (auto& home : homes)
        home = {gen.Int(CELL_LOW, CELL_HIGH), gen.Int(CELL_LOW, CELL_HIGH)};
    std::vector<FieldSpawn> spawns;
    int const count = gen.Int(20, 120);
    for (int i = 0; i < count; ++i)
    {
        bool const object = gen.Chance(0.25f);
        std::uint32_t const at =
            static_cast<std::uint32_t>(gen.Int(0, static_cast<int>(object ? OBJECTS : CREATURES) - 1));
        auto const& home = homes[object ? CREATURES + at : at];
        std::uint32_t const mapId = gen.Chance(0.85f) ? MAP_A : MAP_B;
        float const x = (static_cast<float>(home.first + gen.Int(-1, 1)) + gen.Real(0.01f, 0.99f)) * FIELD_CELL_YARDS;
        float const y = (static_cast<float>(home.second + gen.Int(-1, 1)) + gen.Real(0.01f, 0.99f)) * FIELD_CELL_YARDS;
        spawns.push_back(MakeSpawn(object ? FieldKind::Object : FieldKind::Creature,
                                   (object ? FIRST_OBJECT : FIRST_CREATURE) + at, mapId, x, y));
    }
    w.mapId = MAP_A;
    if (gen.Chance(0.75f))
    {
        FieldSpawn const& spawn = spawns[static_cast<std::size_t>(gen.Int(0, count - 1))];
        w.x = spawn.x + gen.Real(-30.0f, 30.0f);
        w.y = spawn.y + gen.Real(-30.0f, 30.0f);
    }
    else
    {
        w.x = gen.Real(static_cast<float>(CELL_LOW), static_cast<float>(CELL_HIGH + 1)) * FIELD_CELL_YARDS;
        w.y = gen.Real(static_cast<float>(CELL_LOW), static_cast<float>(CELL_HIGH + 1)) * FIELD_CELL_YARDS;
    }
    for (std::size_t at = 0; at < spawns.size(); ++at)
        spawns[at].guid = static_cast<std::uint32_t>(at + 1);
    std::vector<std::tuple<std::uint32_t, float, float>> nodes = {{NODE_A, w.x, w.y}};
    for (std::uint32_t n = 1; n <= OTHER_NODES; ++n)
    {
        // y before x: the order MSVC evaluates two draws in one call, so that every compiler makes the same orders
        float const y = w.y + gen.Real(-NODE_SPREAD, NODE_SPREAD);
        float const x = w.x + gen.Real(-NODE_SPREAD, NODE_SPREAD);
        nodes.emplace_back(NODE_A + n, x, y);
    }
    for (FieldSpawn const& spawn : spawns)
    {
        if (spawn.mapId != MAP_A)
            continue;
        for (auto const& [node, nodeX, nodeY] : nodes)
            if (Yards(spawn.x, spawn.y, nodeX, nodeY) <= HELD_YARDS && gen.Chance(0.85f))
            {
                w.members.insert({node, spawn.kind, spawn.guid});
                w.nodesOfEntry[{spawn.kind, spawn.entry}].insert(node);
            }
        if (std::abs(spawn.x - w.x) <= 260.0f && std::abs(spawn.y - w.y) <= 260.0f)
            w.near.push_back(static_cast<std::size_t>(&spawn - spawns.data()));
    }
    w.node = gen.Chance(0.9f) ? NODE_A : 0;
    w.dataset = gen.Chance(0.93f);

    std::set<std::pair<std::uint32_t, std::uint32_t>> taken;
    int const needs = gen.Int(1, 8);
    for (int i = 0; i < needs; ++i)
    {
        std::uint32_t const quest = FIRST_QUEST + static_cast<std::uint32_t>(gen.Int(0, 5));
        int const roll = gen.Int(0, 99);
        std::uint32_t const objective =
            roll < 10 ? HAND_IN : (roll < 15 ? TAKE : static_cast<std::uint32_t>(gen.Int(0, 5)));
        if (!taken.insert({quest, objective}).second)
            continue;
        std::vector<NeedSource> sources;
        int const sourceCount = gen.Int(1, 2);
        for (int s = 0; s < sourceCount; ++s)
        {
            bool const object = gen.Chance(0.3f);
            std::uint32_t const entry =
                object ? FIRST_OBJECT + static_cast<std::uint32_t>(gen.Int(0, OBJECTS - 1))
                       : FIRST_CREATURE + static_cast<std::uint32_t>(gen.Int(0, CREATURES + UNSPAWNED - 1));
            sources.push_back({object ? FieldKind::Object : FieldKind::Creature, entry, 1.0f});
        }
        NeedKind const kind = objective == HAND_IN ? NeedKind::HandIn
                              : objective == TAKE  ? NeedKind::Take
                                                   : static_cast<NeedKind>(gen.Int(0, 3));
        std::uint32_t const left = objective >= TAKE ? 1 : static_cast<std::uint32_t>(gen.Int(0, 6));
        w.needs.push_back(MakeNeed(quest, objective, kind, std::move(sources), left));
        w.needs.back().wide = objective < TAKE && gen.Chance(0.05f);
        if (gen.Chance(0.25f))
        {
            std::uint32_t const trigger = FIRST_TRIGGER + static_cast<std::uint32_t>(i);
            w.needs.back().places.push_back({MAP_A, w.x, w.y, 20.0f, trigger, {}});
            if (gen.Chance(0.6f))
                w.triggers.insert({NODE_A + static_cast<std::uint32_t>(gen.Int(0, OTHER_NODES)), trigger});
        }
    }
    w.spawns = std::move(spawns);
    w.targets = Plant(w.spawns, w.members, w.triggers);
    return w;
}

struct Invariants
{
    Invariant expectExact{
        "Expect: the expected needs are the open objectives and hand-ins worked at the node, no more"};
    Invariant openExact{"Open: every need with credits left, with its count"};
    Invariant pickAllowed{"Pick never returns a need whose objective is closed"};
    Invariant pickJudged{"a target awareness leaves or does not see is never picked (QS16a)"};
    Invariant judgedOnce{"a look asks awareness only of creatures, none twice, and stops at the first take"};
    Invariant leftCounted{"each left answer counts once on the order; an unknown one never counts or stamps"};
    Invariant dangerEnd{"a quiet end is danger exactly when a target was left since the quiet began, else dry"};
    Invariant pickField{
        "a pick after the arrival is on a field order's map, whichever node holds it (QT29); a way's is of its place"};
    Invariant pickBest{
        "Pick: a candidate it may take worth most per second (walk at run speed and its seconds), the "
        "nearest among equals; none only when there is none (QS25b)"};
    Invariant neverDone{"an order never ends done while an expected need is open"};
    Invariant neverDry{"an order never ends dry or danger while a candidate it may take is in reach"};
    Invariant doneLive{"an order ends done once its expected needs are closed"};
    Invariant dryLive{"an order ends once its place gave nothing for the look time"};
    Invariant timeLive{"an order ends once its stay has passed"};
    Invariant bounded{"every order ends within its minutes' bound"};
    Invariant noFailure{"only no_ender is Abandoned (the failure row), each end its outcome"};
    Invariant credits{"the row's credits and quests are the rises of the log's progress"};
    Invariant row{"the row's amount unpacks to its credits, minutes and cell; its source to word and end"};
    Invariant neverDoneHandIn{"an order that expects a hand-in never ends done while that quest is not handed in"};
    Invariant quietEnd{"after the look time an order ends no_ender while an expected hand-in is open, else dry"};
    Invariant quietLate{"dry and no_ender come only after the look time without a find at the place"};
    Invariant noEnderRows{"no_ender gives up each expected hand-in not handed in once, no other quest"};
    Invariant handInsOnce{"handIns counts each quest handed in on the order once"};
    Invariant twice{"the rules applied twice change nothing more (NoteHandIns, End)"};
    Invariant wayOrder{"WayOrder: a way to the point, nothing expected, the end its arrival, the allowance given"};
    Invariant pickWay{"a pick is of the place or, before the arrival, within the allowance on the way"};
    Invariant wayLine{"on the way a candidate on the line to the place is always taken (open, within reach)"};
    Invariant wayBehind{"a candidate behind the bot beyond the allowance, not of the place, is never taken"};
    Invariant wayWider{"a larger allowance never drops a candidate"};
    Invariant wayAtPlace{"a way at the place, and with no allowance, takes by the place's rule"};
    Invariant seenTaken{"QT29: an arrived field order takes a target exactly when it is on its map"};
    Invariant fightOwner{
        "QT29: a field order chooses the next fight at its place (arrived, or at its aim) on its map; a way never"};
    Invariant onOrder{"OnOrder: of the place, or the allowance on the way, as the harness's rule"};
    Invariant memberFar{"QS25a: a member of the order's node beyond the reach is of the place"};
    Invariant otherNear{"QS25a: a spawn the order's node does not hold is not of the place, however near"};
    Invariant summonedReach{"QS25a: a target without a spawn is of a node's place exactly within the reach"};
    Invariant heldOnOrder{"the held target is the nearest one the order takes (a nearer one off the way is left)"};
    Invariant wayEnd{"a way ends arrived once arrived with no work found, time only when never so, else replaced"};
    std::size_t withExpected{0};
    std::size_t withHandIns{0};
    std::size_t ends[10]{};  // by QuestOrderEnd
};

StatusEnd::Outcome ExpectedOutcome(QuestOrderEnd end)
{
    switch (end)
    {
        case QuestOrderEnd::Done:
            return StatusEnd::Outcome::Finished;
        case QuestOrderEnd::Arrived:
            return StatusEnd::Outcome::Arrived;
        case QuestOrderEnd::Bags:
        case QuestOrderEnd::EnderAway:
        case QuestOrderEnd::Time:
        case QuestOrderEnd::Dry:
        case QuestOrderEnd::Danger:
            return StatusEnd::Outcome::TimedOut;
        case QuestOrderEnd::NoEnder:
            return StatusEnd::Outcome::Abandoned;
        default:
            return StatusEnd::Outcome::Ordered;
    }
}

void CheckExpect(World const& w, QuestOrder const& order, Invariants& inv, std::size_t at)
{
    std::set<std::pair<std::uint32_t, std::uint32_t>> want;
    for (Need const& need : w.needs)
        if (HarnessExpects(w, need))
            want.insert({need.quest, need.objective});
    std::set<std::pair<std::uint32_t, std::uint32_t>> got;
    bool credited = true;
    for (QuestOrderNeed const& expected : order.expected)
    {
        got.insert({expected.quest, expected.objective});
        auto const it = std::find_if(w.needs.begin(), w.needs.end(), [&expected](Need const& need)
                                     { return need.quest == expected.quest && need.objective == expected.objective; });
        credited = credited && it != w.needs.end() && expected.credits == it->left;
    }
    inv.expectExact.Note(
        want == got && got.size() == order.expected.size() && credited, at,
        "expected " + std::to_string(order.expected.size()) + ", harness " + std::to_string(want.size()));
    std::vector<QuestOrderOpen> const open = X::Open(w.needs);
    std::size_t wantOpen = 0;
    bool same = true;
    for (Need const& need : w.needs)
    {
        if (!need.left)
            continue;
        same = same && wantOpen < open.size() && open[wantOpen].quest == need.quest &&
               open[wantOpen].objective == need.objective && open[wantOpen].left == need.left;
        ++wantOpen;
    }
    inv.openExact.Note(same && open.size() == wantOpen, at, "open " + std::to_string(open.size()));
}

std::string Name(std::optional<QuestOrderEnd> end) { return end ? QuestOrderEndName(*end) : "none"; }

// WQ20: a candidate the way's generator adds for an open need (no hand-in: a look seeks no ender) at a point
X::Candidate WayCandidate(Gen& way, QuestOrderRun const& run, World const& w, float x, float y)
{
    X::Candidate candidate;
    candidate.need = static_cast<std::uint32_t>(way.Int(0, static_cast<int>(run.open.size())));
    if (candidate.need < run.open.size() && run.open[candidate.need].objective == HAND_IN)
        candidate.need = static_cast<std::uint32_t>(run.open.size());
    candidate.kind = way.Chance(0.25f) ? FieldKind::Object : FieldKind::Creature;
    candidate.guid = candidate.kind == FieldKind::Object ? 0 : static_cast<std::uint64_t>(way.Int(1, 1 << 30));
    candidate.mapId = w.mapId;
    candidate.x = x;
    candidate.y = y;
    return candidate;
}

// One generated order ticked to its end; show traces it. way draws what WQ20 adds, so gen's draws stay WQ19's
// QS25b: a candidate's worth per second as the step's text gives it (its own sum, not Pick's)
float HarnessPerSecond(X::Candidate const& candidate, X::PickAsk const& ask)
{
    float const seconds =
        candidate.kind == FieldKind::Object ? Planner::QuestPlan::OBJECT_SECONDS : Planner::QuestPlan::KILL_SECONDS;
    return candidate.value /
           (std::hypot(candidate.x - ask.x, candidate.y - ask.y) / std::max(ask.runSpeed, 1.0f) + seconds);
}

// Whether a candidate beats another for Pick: more worth per second, or as much and nearer
bool HarnessBeats(X::Candidate const& one, X::Candidate const& other, X::PickAsk const& ask)
{
    constexpr float SAME = 1e-5f;
    float const a = HarnessPerSecond(one, ask);
    float const b = HarnessPerSecond(other, ask);
    if (a > b * (1.0f + SAME) + 1e-9f)
        return true;
    return std::abs(a - b) <= b * SAME &&
           std::hypot(one.x - ask.x, one.y - ask.y) + 1e-3f < std::hypot(other.x - ask.x, other.y - ask.y);
}

void RunOrder(Gen& gen, Gen& way, Gen& worth, World const& w, Invariants& inv, std::size_t at, bool show)
{
    X::NodeView const view = ViewOf(w);
    Members const* const members = MembersOf(w);
    QuestOrder order = X::FieldOrder(view, w.needs, w.mapId, w.node, w.x, w.y, 0.0f, gen.Real(0.5f, 20.0f));
    order.walkMinutes = gen.Chance(0.3f) ? 0.0f : gen.Real(0.1f, 6.0f);
    if (gen.Chance(0.1f))
        order.end = QuestOrderEnd::Arrived;
    CheckExpect(w, order, inv, at);
    inv.withExpected += order.expected.empty() ? 0 : 1;
    inv.withHandIns += HarnessHandInOpen(order, {}) ? 1 : 0;
    // WQ20: a quarter of the orders keep no allowance (WQ19a's field rule), a quarter are field orders with one, half
    // are ways; the bot walks to the place from a point 150 to 600 yards off
    int const shape = way.Int(0, 3);
    float const allowance = way.Real(5.0f, 250.0f);
    bool const isWay = shape >= 2;
    if (isWay)
    {
        QuestOrder made = X::WayOrder(w.mapId, w.x, w.y, 0.0f, allowance);
        inv.wayOrder.Note(made.word == QuestOrderWord::Way && made.end == QuestOrderEnd::Arrived &&
                              made.expected.empty() && made.mapId == w.mapId && made.x == w.x && made.y == w.y &&
                              made.cell == FieldCellKeyAt(w.mapId, w.x, w.y) && made.allowanceYards == allowance &&
                              made.minutes == X::WAY_MINUTES,
                          at, "way order");
        made.walkMinutes = order.walkMinutes;
        order = made;
    }
    else if (shape == 1)
        order.allowanceYards = allowance;
    float const angle = way.Real(0.0f, 6.2831853f);
    float const from = way.Real(150.0f, 600.0f);
    float const startX = w.x + from * std::cos(angle);
    float const startY = w.y + from * std::sin(angle);

    QuestOrderRun run;
    run.order = order;
    // odd stamps: a tick never falls on 0, which the run would keep as 1
    std::uint32_t const base = 1u | (gen.Chance(0.2f) ? 0xFFFFFFFFu - static_cast<std::uint32_t>(gen.Int(0, 400000))
                                                      : static_cast<std::uint32_t>(gen.Int(1, 1000000000)));
    run.startedAt = X::Stamp(base);
    run.open = X::Open(w.needs);
    for (Need const& need : w.needs)  // the executor marks every quest of the log at the start
        X::Note(run.marks, need.quest, 0);
    std::uint32_t const stayMs = static_cast<std::uint32_t>(order.minutes * static_cast<float>(MS_PER_MINUTE));
    std::uint32_t const walkTicks =
        static_cast<std::uint32_t>(order.walkMinutes * static_cast<float>(MS_PER_MINUTE) / TICK_MS);
    int const arrival = gen.Chance(0.15f) ? NEVER : gen.Int(0, static_cast<int>(walkTicks * 3 / 2));
    double const boundMs = (X::WALK_SLACK * order.walkMinutes + 2.0 * order.minutes) * MS_PER_MINUTE + 2.0 * TICK_MS;
    int const cap = static_cast<int>(boundMs / TICK_MS) + 4;
    // WQ20b: before the arrival the walk's clock restarts at each count of the log (a credit, a hand-in); the counts
    // are finite, so every order still ends: within the walk bound once per count and once more, then the stay
    run.lastCount = run.startedAt;
    std::uint32_t counts = 0;
    for (QuestOrderOpen const& need : run.open)
        counts += need.objective == HAND_IN ? 1 : need.left;
    double const countedMs = (X::WALK_SLACK * order.walkMinutes + order.minutes) * MS_PER_MINUTE * (counts + 1) +
                             order.minutes * MS_PER_MINUTE + 2.0 * TICK_MS;
    double const endMs = std::max(boundMs, countedMs);
    int const loopCap = static_cast<int>(endMs / TICK_MS) + 4;
    // WQ19b: the giver search hands a ready quest in at a tick of its own, on the way or at the place; some enders
    // never take it (out of reach, the reward does not fit)
    std::map<std::uint32_t, int> handAt;  // per quest of an open hand-in need
    for (QuestOrderOpen const& need : run.open)
        if (need.objective == HAND_IN)
            handAt[need.quest] = gen.Chance(0.35f) ? NEVER : gen.Int(0, cap);
    std::set<std::uint32_t> handedIn;
    auto const rewarded = [&handedIn](std::uint32_t quest) { return handedIn.count(quest) > 0; };
    std::map<std::uint32_t, std::uint32_t> progress;  // per quest
    std::map<std::uint32_t, std::uint32_t> gained;
    int lastFound = NEVER;
    // QT10: the tick a field order at a node first stands at its point (some never do), from its own stream so the
    // rest of the run stays as it was
    bool const hasPoint = !isWay && order.node;
    Gen point{std::mt19937(static_cast<std::uint32_t>(at) ^ 0x51ED270Bu)};
    int const pointTick = arrival == NEVER || point.Chance(0.1f) ? NEVER : arrival + point.Int(0, 400);
    int lastLeft = NEVER;  // QS16a: the last tick a look left a target
    int freeAt = NEVER;    // WQ20b: the first tick at or after the arrival with no work found
    if (show)
        std::printf("order %zu: map %u (%.1f, %.1f) level %d, %zu needs, %zu expected, %.2f min, walk %.2f min, %s\n",
                    at, w.mapId, w.x, w.y, w.level, w.needs.size(), order.expected.size(), order.minutes,
                    order.walkMinutes, arrival == NEVER ? "never arrives" : "arrives");
    std::optional<QuestOrderEnd> end;
    std::uint32_t lastNow = base;
    bool lastFinding = false;
    int k = 0;
    for (; k <= loopCap && !end; ++k)
    {
        std::uint32_t const now = base + static_cast<std::uint32_t>(k) * TICK_MS;
        bool const arrived = arrival != NEVER && k >= arrival;
        if (arrived && !run.arrivedAt)
            run.arrivedAt = X::Stamp(now);
        if (hasPoint && k == pointTick)
            run.pointAt = X::Stamp(now);
        bool handedNow = false;
        for (auto const& [quest, tick] : handAt)
            if (tick != NEVER && tick == k)
                handedNow = handedIn.insert(quest).second || handedNow;
        std::uint32_t const handed = X::NoteHandIns(run, now, rewarded);
        if (handed)  // the caller counts the log again
            X::NoteCounted(run, now);
        if (handedNow)
            lastFound = k;
        // on the way the bot stands on the line from its start, short of the place
        float const share =
            std::min(0.97f, static_cast<float>(k) /
                                static_cast<float>(arrival == NEVER ? walkTicks * 3 / 2 + 1 : std::max(arrival, 1)));
        X::PickAsk ask;
        ask.x = arrived ? w.x + gen.Real(-40.0f, 40.0f) : startX + (w.x - startX) * share;
        ask.y = arrived ? w.y + gen.Real(-40.0f, 40.0f) : startY + (w.y - startY) * share;
        ask.onWay = !arrived;
        std::vector<X::Candidate> candidates(static_cast<std::size_t>(gen.Int(0, arrived ? 5 : 2)));
        for (X::Candidate& candidate : candidates)
        {
            candidate.need = static_cast<std::uint32_t>(gen.Int(0, static_cast<int>(run.open.size())));
            if (candidate.need < run.open.size() && run.open[candidate.need].objective == HAND_IN)
                candidate.need = static_cast<std::uint32_t>(run.open.size());  // a look seeks no ender
            candidate.kind = gen.Chance(0.25f) ? FieldKind::Object : FieldKind::Creature;
            candidate.guid = candidate.kind == FieldKind::Object ? 0 : static_cast<std::uint64_t>(gen.Int(1, 1 << 30));
            candidate.mapId = gen.Chance(0.95f) ? w.mapId : MAP_B + 7;
            candidate.x = w.x + gen.Real(-260.0f, 260.0f);
            candidate.y = w.y + gen.Real(-260.0f, 260.0f);
            // QS25a: most are spawns of the world near the point (moved off their spawn point a little), the rest
            // summoned
            if (!w.near.empty() && gen.Chance(0.6f))
            {
                FieldSpawn const& spawn =
                    w.spawns[w.near[static_cast<std::size_t>(gen.Int(0, static_cast<int>(w.near.size()) - 1))]];
                candidate.kind = spawn.kind;
                candidate.guid = spawn.kind == FieldKind::Object ? 0 : candidate.guid;
                candidate.spawn = spawn.guid;
                candidate.mapId = spawn.mapId;
                candidate.x = spawn.x + gen.Real(-10.0f, 10.0f);
                candidate.y = spawn.y + gen.Real(-10.0f, 10.0f);
            }
        }
        std::erase_if(
            candidates, [&order, members, &ask](X::Candidate const& candidate)
            { return Ambiguous(order, members, ask, candidate.spawn, candidate.mapId, candidate.x, candidate.y); });
        // WQ20: on the way one candidate on the line to the place, one behind the bot beyond the allowance, one off the
        // line about the allowance
        std::optional<std::size_t> line;
        std::optional<std::size_t> behind;
        float const dx = w.x - ask.x;
        float const dy = w.y - ask.y;
        float const length = std::hypot(dx, dy);
        if (!arrived && length > 1.0f)
        {
            if (way.Chance(0.6f))
            {
                float const t = way.Real(0.0f, 1.0f);
                candidates.push_back(WayCandidate(way, run, w, ask.x + dx * t, ask.y + dy * t));
                line = candidates.size() - 1;
            }
            if (way.Chance(0.5f))
            {
                float const d = way.Real(0.5f * order.allowanceYards + 1.0f, 0.5f * order.allowanceYards + 200.0f);
                candidates.push_back(WayCandidate(way, run, w, ask.x - dx / length * d, ask.y - dy / length * d));
                behind = candidates.size() - 1;
            }
            if (way.Chance(0.6f))
            {
                float const t = way.Real(-0.2f, 1.2f);
                float const off = way.Real(-1.2f, 1.2f) * std::max(order.allowanceYards, 20.0f);
                X::Candidate const candidate =
                    WayCandidate(way, run, w, ask.x + dx * t - dy / length * off, ask.y + dy * t + dx / length * off);
                if (!Ambiguous(order, members, ask, candidate.spawn, candidate.mapId, candidate.x, candidate.y))
                    candidates.push_back(candidate);
            }
        }
        // QS25b: each candidate's kind and its worth (a third worth nothing: a talk's, a kind of no open need; some
        // equal), and the bot's run speed, from their own stream so the rest of the run stays as it was
        ask.runSpeed = worth.Real(0.5f, 14.0f);
        for (X::Candidate& candidate : candidates)
        {
            candidate.entry = static_cast<std::uint32_t>(worth.Int(1, 6));
            candidate.value = worth.Chance(0.3f) ? 0.0f : (worth.Chance(0.3f) ? 1.0f : worth.Real(0.05f, 5.0f));
        }
        // QS16a: the look asks the harness's awareness of the creature each pick would return (NoteJudged as the
        // executor's Judge)
        std::size_t asked = 0;
        std::size_t askedWrong = 0;  // an object, or a candidate asked twice
        std::size_t leftNow = 0;
        std::uint16_t const refusedBefore = run.refused;
        std::uint32_t const lastLeftBefore = run.lastLeft;
        auto const judge = [&](X::Candidate const& candidate)
        {
            ++asked;
            askedWrong += candidate.kind == FieldKind::Object || candidate.judged != TargetJudgement::Unasked;
            TargetJudgement const answer = Verdict(candidate.guid);
            leftNow += X::NoteJudged(run, answer, now);
            return answer;
        };
        std::optional<std::size_t> const pick = X::PickJudged(candidates, run.open, run.order, view, ask, judge);
        {
            std::size_t answered = 0;
            std::size_t left = 0;
            for (X::Candidate const& candidate : candidates)
            {
                answered += candidate.judged != TargetJudgement::Unasked;
                left += candidate.judged == TargetJudgement::Left;
            }
            bool const stoppedAtTake = !pick || asked == 0 || candidates[*pick].kind == FieldKind::Object ||
                                       candidates[*pick].judged == TargetJudgement::Take;
            inv.judgedOnce.Note(askedWrong == 0 && answered == asked && stoppedAtTake, at, "tick " + std::to_string(k));
            inv.leftCounted.Note(leftNow == left && run.refused == refusedBefore + leftNow &&
                                     (leftNow > 0 || run.lastLeft == lastLeftBefore),
                                 at, "tick " + std::to_string(k));
            if (leftNow > 0)
                lastLeft = k;
        }
        std::optional<std::size_t> nearest;
        float nearestYards = 0.0f;
        for (std::size_t c = 0; c < candidates.size(); ++c)
        {
            if (!HarnessTakes(candidates[c], run.open, order, members, ask))
                continue;
            float const yards = std::hypot(candidates[c].x - ask.x, candidates[c].y - ask.y);
            if (!nearest || yards < nearestYards)
            {
                nearest = c;
                nearestYards = yards;
            }
        }
        if (pick)
        {
            X::Candidate const& picked = candidates[*pick];
            inv.pickAllowed.Note(HarnessOpen(run.open, picked.need), at, "need " + std::to_string(picked.need));
            inv.pickJudged.Note(HarnessTake(picked), at, "guid " + std::to_string(picked.guid));
            if (!ask.onWay)
                inv.pickField.Note(
                    isWay ? HarnessAtPlace(order, members, picked.kind, picked.spawn, picked.mapId, picked.x, picked.y)
                          : picked.mapId == order.mapId,
                    at, "not of the place");
            inv.pickWay.Note(
                HarnessOnOrder(order, members, ask, picked.kind, picked.spawn, picked.mapId, picked.x, picked.y), at,
                "off the way by " + std::to_string(HarnessExtra(order, ask, picked.x, picked.y)));
            // the picked need's seek holds the nearest of its targets that the order takes (ValidTarget's rule)
            std::optional<int> held;
            std::optional<int> want;
            float heldYards = 0.0f;
            float wantYards = 0.0f;
            int const targets = way.Int(1, 4);
            for (int t = 0; t < targets; ++t)
            {
                float const along = way.Real(0.0f, 1.0f);
                bool const near = way.Chance(0.5f);
                float const tx = near ? ask.x + way.Real(-90.0f, 90.0f) : ask.x + dx * along;
                float const ty = near ? ask.y + way.Real(-90.0f, 90.0f) : ask.y + dy * along;
                if (Ambiguous(order, members, ask, 0, w.mapId, tx, ty))
                    continue;
                float const yards = std::hypot(tx - ask.x, ty - ask.y);
                if (X::OnOrder(order, view, ask, FieldKind::Creature, 0, w.mapId, tx, ty) &&
                    (!held || yards < heldYards))
                {
                    held = t;
                    heldYards = yards;
                }
                if (HarnessOnOrder(order, members, ask, FieldKind::Creature, 0, w.mapId, tx, ty) &&
                    (!want || yards < wantYards))
                {
                    want = t;
                    wantYards = yards;
                }
            }
            inv.heldOnOrder.Note(held == want, at, "tick " + std::to_string(k));
        }
        {
            X::PickAsk atPlace = ask;
            atPlace.onWay = false;
            QuestOrder noWay = order;
            noWay.allowanceYards = 0.0f;
            QuestOrder wider = order;
            wider.allowanceYards += way.Real(0.0f, 100.0f);
            for (X::Candidate const& candidate : candidates)
            {
                bool const takes = X::Takes(candidate, run.open, order, view, ask);
                inv.wayWider.Note(!takes || X::Takes(candidate, run.open, wider, view, ask), at,
                                  "tick " + std::to_string(k));
                if (isWay)
                    inv.wayAtPlace.Note(X::Takes(candidate, run.open, order, view, atPlace) ==
                                            X::Takes(candidate, run.open, noWay, view, ask),
                                        at, "tick " + std::to_string(k));
                else
                    inv.seenTaken.Note(
                        X::OnOrder(order, view, atPlace, candidate.kind, candidate.spawn, candidate.mapId, candidate.x,
                                   candidate.y) == (candidate.mapId == order.mapId),
                        at, "tick " + std::to_string(k));
                inv.onOrder.Note(
                    X::OnOrder(order, view, ask, candidate.kind, candidate.spawn, candidate.mapId, candidate.x,
                               candidate.y) == HarnessOnOrder(order, members, ask, candidate.kind, candidate.spawn,
                                                              candidate.mapId, candidate.x, candidate.y),
                    at, "tick " + std::to_string(k));
                if (!order.node || !members || candidate.mapId != order.mapId)
                    continue;
                bool const ofPlace =
                    X::AtPlace(order, view, candidate.kind, candidate.spawn, candidate.mapId, candidate.x, candidate.y);
                double const yards = Yards(candidate.x, candidate.y, order.x, order.y);
                bool const member = members->count({order.node, candidate.kind, candidate.spawn}) > 0;
                if (candidate.spawn && member && yards > REACH)
                    inv.memberFar.Note(ofPlace, at, "spawn " + std::to_string(candidate.spawn));
                if (candidate.spawn && !member && yards < REACH)
                    inv.otherNear.Note(!ofPlace, at, "spawn " + std::to_string(candidate.spawn));
                if (!candidate.spawn)
                    inv.summonedReach.Note(ofPlace == (yards <= REACH), at, std::to_string(yards) + " yards");
            }
            if (line && order.allowanceYards > 0.0f && HarnessOpen(run.open, candidates[*line].need) &&
                HarnessTake(candidates[*line]))
                inv.wayLine.Note(X::Takes(candidates[*line], run.open, order, view, ask), at,
                                 "tick " + std::to_string(k));
            X::Candidate const* const back = behind ? &candidates[*behind] : nullptr;
            if (back && !HarnessAtPlace(order, members, back->kind, back->spawn, back->mapId, back->x, back->y))
                inv.wayBehind.Note(!X::Takes(*back, run.open, order, view, ask), at, "tick " + std::to_string(k));
        }
        bool beaten = false;
        if (pick)
            for (X::Candidate const& candidate : candidates)
                beaten = beaten || (HarnessTakes(candidate, run.open, order, members, ask) &&
                                    HarnessBeats(candidate, candidates[*pick], ask));
        inv.pickBest.Note(pick.has_value() == nearest.has_value() && !beaten, at, "tick " + std::to_string(k));

        bool const working = pick.has_value();
        if (working)
        {
            run.lastFound = X::Stamp(now);
            lastFound = k;
            QuestOrderOpen& need = run.open[candidates[*pick].need];
            if (gen.Chance(0.35f) && need.left)
            {
                --need.left;
                std::uint32_t const added = X::Note(run.marks, need.quest, ++progress[need.quest]);
                ++gained[need.quest];
                (run.arrivedAt ? run.placeCredits : run.wayCredits) += added;
                X::NoteCounted(run, now);  // a credit counts the log again
            }
        }
        if (gen.Chance(0.01f) && !progress.empty())  // a quest left the log (abandoned): its progress falls
        {
            auto it = progress.begin();
            std::advance(it, gen.Int(0, static_cast<int>(progress.size()) - 1));
            it->second = 0;
            X::Note(run.marks, it->first, 0);
        }
        if (gen.Chance(0.0015f))
            run.replaced = true;

        bool const finding = working || handed > 0;
        if (arrived && !finding && freeAt == NEVER)
            freeAt = k;
        end = X::End(run, now, finding);
        lastNow = now;
        lastFinding = finding;
        bool const expectedOpen = HarnessExpectedOpen(order, run.open, handedIn);
        if (show)
            std::printf("  tick %d: %zu candidates, pick %s, %s\n", k, candidates.size(),
                        pick ? std::to_string(*pick).c_str() : "none", Name(end).c_str());
        if (end == QuestOrderEnd::Done)
            inv.neverDone.Note(!expectedOpen, at, "tick " + std::to_string(k));
        if (end == QuestOrderEnd::Done)
            inv.neverDoneHandIn.Note(!HarnessHandInOpen(order, handedIn), at, "tick " + std::to_string(k));
        if (end == QuestOrderEnd::Dry || end == QuestOrderEnd::Danger)
            inv.neverDry.Note(!nearest, at, "tick " + std::to_string(k));
        if (order.end == QuestOrderEnd::Done && !order.expected.empty() && !expectedOpen && !run.replaced)
            inv.doneLive.Note(end == QuestOrderEnd::Done, at, "tick " + std::to_string(k) + ": " + Name(end));
        // NEVER: a node order short of its point with no find since the arrival has no quiet yet
        int const found = lastFound >= arrival ? lastFound : NEVER;
        int const reachedAt = pointTick != NEVER && k >= pointTick ? pointTick : NEVER;
        int const quietFrom = hasPoint ? std::max(reachedAt, found) : std::max(arrival, lastFound);
        bool const quietRuns = quietFrom != NEVER;
        if (end == QuestOrderEnd::Dry || end == QuestOrderEnd::Danger)
            inv.dangerEnd.Note((end == QuestOrderEnd::Danger) ==
                                   (lastLeft != NEVER && (quietRuns ? lastLeft >= quietFrom : lastLeft == k)),
                               at, "tick " + std::to_string(k) + ": " + Name(end));
        if (end == QuestOrderEnd::Dry || end == QuestOrderEnd::NoEnder || end == QuestOrderEnd::Danger)
        {
            inv.quietEnd.Note((end == QuestOrderEnd::NoEnder) == HarnessHandInOpen(order, handedIn), at,
                              "tick " + std::to_string(k) + ": " + Name(end));
            inv.quietLate.Note(arrived && !finding && quietRuns &&
                                   (k - quietFrom) * static_cast<int>(TICK_MS) >= static_cast<int>(X::LOOK_MS),
                               at, "tick " + std::to_string(k) + ": " + Name(end));
        }
        if (arrived && !nearest && quietRuns &&
            (k - quietFrom) * static_cast<int>(TICK_MS) >= static_cast<int>(X::LOOK_MS))
            inv.dryLive.Note(end.has_value(), at, "tick " + std::to_string(k));
        if (arrived && static_cast<double>(k - arrival) * TICK_MS >= stayMs)
            inv.timeLive.Note(end.has_value(), at, "tick " + std::to_string(k));
        // far from the aim only the executor's mark counts; at the aim no mark is needed
        inv.fightOwner.Note(X::ChoosesFights(run, w.mapId, NOWHERE_YARDS) == (!isWay && arrived) &&
                                X::ChoosesFights(run, w.mapId, 0.0f) == !isWay &&
                                !X::ChoosesFights(run, w.mapId == MAP_A ? MAP_B : MAP_A, 0.0f),
                            at, "tick " + std::to_string(k));
    }
    inv.bounded.Note(end.has_value() && static_cast<double>(k - 1) * TICK_MS <= endMs, at,
                     "tick " + std::to_string(k - 1) + " of bound " + std::to_string(endMs) + " ms");
    if (!end)
        return;
    ++inv.ends[static_cast<std::size_t>(*end)];
    if (isWay)
        inv.wayEnd.Note((*end == QuestOrderEnd::Arrived && freeAt != NEVER && k - 1 == freeAt) ||
                            (*end == QuestOrderEnd::Time && freeAt == NEVER) || *end == QuestOrderEnd::Replaced,
                        at, Name(end) + " at tick " + std::to_string(k - 1));
    inv.noFailure.Note((X::OutcomeOf(*end) == StatusEnd::Outcome::Abandoned) == (*end == QuestOrderEnd::NoEnder) &&
                           X::OutcomeOf(*end) == ExpectedOutcome(*end),
                       at, Name(end));
    if (*end == QuestOrderEnd::NoEnder)
    {
        std::vector<std::uint32_t> const rows = X::NoEnderQuests(run);
        std::set<std::uint32_t> want;
        for (QuestOrderNeed const& expected : order.expected)
            if (expected.objective == HAND_IN && !handedIn.count(expected.quest))
                want.insert(expected.quest);
        inv.noEnderRows.Note(std::set<std::uint32_t>(rows.begin(), rows.end()) == want && rows.size() == want.size(),
                             at, std::to_string(rows.size()) + " rows, harness " + std::to_string(want.size()));
    }
    inv.handInsOnce.Note(run.handIns == handedIn.size(), at,
                         std::to_string(run.handIns) + " of " + std::to_string(handedIn.size()));
    QuestOrderRun again = run;
    std::uint32_t const more = X::NoteHandIns(again, lastNow, rewarded);
    inv.twice.Note(more == 0 && again.handIns == run.handIns && again.lastFound == run.lastFound &&
                       X::End(again, lastNow, lastFinding) == end,
                   at, std::to_string(more) + " more");
    std::uint32_t sum = 0;
    std::uint32_t quests = 0;
    for (auto const& [quest, n] : gained)
    {
        sum += n;
        quests += n ? 1 : 0;
    }
    std::uint32_t marked = 0;
    for (QuestOrderMark const& mark : run.marks)
        marked += mark.gained;
    inv.credits.Note(
        sum == run.placeCredits + run.wayCredits && sum == marked && quests == X::QuestsCredited(run.marks), at,
        std::to_string(sum) + " credits of " + std::to_string(quests) + " quests");
    std::uint32_t const minutes = static_cast<std::uint32_t>(k) * TICK_MS / MS_PER_MINUTE;
    Unpacked const u = Unpack(X::RowAmount(run.placeCredits, run.wayCredits, minutes, order.cell));
    std::string const source = std::string(QuestOrderWordName(order.word)) + ":" + QuestOrderEndName(*end);
    inv.row.Note(u.placeCredits == run.placeCredits && u.wayCredits == run.wayCredits && u.minutes == minutes &&
                     u.cellX == CellOf(w.x) && u.cellY == CellOf(w.y) && source == X::RowSource(order.word, *end),
                 at, X::RowSource(order.word, *end));
}

void GeneratedOrders(std::uint32_t seed, std::size_t show)
{
    Gen gen{std::mt19937(seed)};
    Gen way{std::mt19937(seed ^ 0x9E3779B9u)};
    Gen worth{std::mt19937(seed ^ 0x85EBCA6Bu)};
    Invariants inv;
    for (std::size_t at = 0; at < ORDERS; ++at)
    {
        World const w = Generate(gen);
        RunOrder(gen, way, worth, w, inv, at, at == show);
    }
    std::printf(
        "seed=%u orders=%zu with expected needs=%zu (hand-ins %zu) ends: done %zu, arrived %zu, time %zu, dry %zu, "
        "replaced %zu, no_ender %zu, danger %zu\n",
        seed, ORDERS, inv.withExpected, inv.withHandIns, inv.ends[0], inv.ends[1], inv.ends[2], inv.ends[3],
        inv.ends[4], inv.ends[5], inv.ends[7]);
    Report(inv.expectExact);
    Report(inv.openExact);
    Report(inv.pickAllowed);
    Report(inv.pickJudged);
    Report(inv.judgedOnce);
    Report(inv.leftCounted);
    Report(inv.dangerEnd);
    Report(inv.pickField);
    Report(inv.pickBest);
    Report(inv.neverDone);
    Report(inv.neverDry);
    Report(inv.doneLive);
    Report(inv.dryLive);
    Report(inv.timeLive);
    Report(inv.bounded);
    Report(inv.noFailure);
    Report(inv.credits);
    Report(inv.row);
    Report(inv.neverDoneHandIn);
    Report(inv.quietEnd);
    Report(inv.quietLate);
    Report(inv.noEnderRows);
    Report(inv.handInsOnce);
    Report(inv.twice);
    Report(inv.wayOrder);
    Report(inv.pickWay);
    Report(inv.wayLine);
    Report(inv.wayBehind);
    Report(inv.wayWider);
    Report(inv.wayAtPlace);
    Report(inv.seenTaken);
    Report(inv.fightOwner);
    Report(inv.onOrder);
    Report(inv.heldOnOrder);
    Report(inv.wayEnd);
    Report(inv.memberFar);
    Report(inv.otherNear);
    Report(inv.summonedReach);
    Check(inv.ends[5] > 0 && inv.ends[0] > 0 && inv.ends[7] > 0 && inv.ends[3] > 0,
          "the generated orders end no_ender, done, danger and dry");
}

// Ticks an order at its place with the given candidates every tick (none: an empty place) until it ends; a quest of
// Returns the end and the seconds after the arrival
// handAt is handed in from that second on (one not in it never is); judge (QS16a): awareness's answer per creature,
// asked anew each look as the executor does (none: each one taken)
std::pair<std::optional<QuestOrderEnd>, std::uint32_t> TickAtPlace(
    QuestOrderRun& run, std::vector<X::Candidate> const& candidates, X::NodeView const& view, X::PickAsk const& ask,
    std::uint32_t limitSeconds, std::map<std::uint32_t, std::uint32_t> const& handAt = {},
    std::function<TargetJudgement(X::Candidate const&)> const& judge = {})
{
    std::uint32_t const base = 5000;
    run.startedAt = base;
    run.arrivedAt = base;
    run.pointAt = base;  // at the place's point (a node order's quiet counts from it)
    for (std::uint32_t s = 0; s <= limitSeconds; s += TICK_MS / 1000)
    {
        std::uint32_t const now = base + s * 1000;
        auto const rewarded = [&handAt, s](std::uint32_t quest)
        {
            auto const it = handAt.find(quest);
            return it != handAt.end() && s >= it->second;
        };
        bool const handed = X::NoteHandIns(run, now, rewarded) > 0;
        std::vector<X::Candidate> look = candidates;
        std::optional<std::size_t> const pick = X::PickJudged(look, run.open, run.order, view, ask,
                                                              [&](X::Candidate const& candidate)
                                                              {
                                                                  TargetJudgement const answer =
                                                                      judge ? judge(candidate) : TargetJudgement::Take;
                                                                  X::NoteJudged(run, answer, now);
                                                                  return answer;
                                                              });
        if (pick)
            run.lastFound = now;
        if (std::optional<QuestOrderEnd> const end = X::End(run, now, pick.has_value() || handed))
            return {end, s};
    }
    return {std::nullopt, limitSeconds};
}

// Questing-3 QT29 (QT.12, QT.15): one owner of the bot's next fight. The engine ranks grind's attack above the
// executor, so a tick is grind's whenever grind picks. OwnerTicks ticks both by that rank from the start of a field
// order whose bot stands `yards` from its aim, in a dense field: a kind grind fights always stands in its reach
// (`grind`), its kill a credit of the order's first open need when the kind is that need's (`valued`); `seen` is what
// the executor's look finds, a kill of its pick a credit unless `credits` is off (a target the bot never gets down).
// The arrival is the executor's mark, as DoOrder sets it. GrindRule: what grind asks before it picks: nothing (the
// ranks alone, the first live fault), the executor's mark alone (the second: an order begun among grind's kinds never
// gets its first tick), or ChoosesFights with the bot's distance
enum class GrindRule
{
    Ranks,
    Mark,
    Place
};

struct OwnerEnd
{
    std::optional<QuestOrderEnd> end;
    std::uint32_t seconds{0};      // the end's second after the start
    std::uint32_t execTicks{0};    // ticks the executor got
    std::uint32_t grindFights{0};  // fights grind began while the order ran
    std::uint32_t left{0};         // credits of the first open need still open
};

struct OwnerField
{
    std::vector<X::Candidate> seen;
    bool grind{true};
    bool valued{true};
    bool credits{true};
    bool leaves{false};  // awareness leaves each candidate
};

OwnerEnd OwnerTicks(QuestOrderRun run, X::NodeView const& view, OwnerField const& field, GrindRule rule, float yards,
                    std::uint32_t limitSeconds)
{
    OwnerEnd result;
    std::uint32_t const base = 5000;
    run.startedAt = base;
    run.arrivedAt = 0;
    run.arriveYards = X::ArriveYards(run.order, view, false);
    X::PickAsk const ask{run.order.x, run.order.y, false};
    for (std::uint32_t s = 0; s <= limitSeconds && !result.end; s += TICK_MS / 1000)
    {
        std::uint32_t const now = base + s * 1000;
        result.seconds = s;
        bool const orders = rule != GrindRule::Ranks &&
                            X::ChoosesFights(run, run.order.mapId, rule == GrindRule::Place ? yards : NOWHERE_YARDS);
        if (field.grind && !orders)
        {
            ++result.grindFights;  // grind's tick: the executor gets none
            if (field.valued && !run.open.empty() && run.open[0].left)
                --run.open[0].left;
            continue;
        }
        ++result.execTicks;
        if (X::ArrivesNow(run, yards))
            run.arrivedAt = run.pointAt = X::Stamp(now);  // the walk on to the point is not modelled
        std::vector<X::Candidate> look = field.seen;
        std::optional<std::size_t> const pick = X::PickJudged(
            look, run.open, run.order, view, ask,
            [&](X::Candidate const&)
            {
                TargetJudgement const answer = field.leaves ? TargetJudgement::Left : TargetJudgement::Take;
                X::NoteJudged(run, answer, now);
                return answer;
            });
        if (pick)
        {
            run.lastFound = now;
            QuestOrderOpen& need = run.open[look[*pick].need];
            if (field.credits && need.left)
                --need.left;
        }
        result.end = X::End(run, now, pick.has_value());
    }
    result.left = run.open.empty() ? 0 : run.open[0].left;
    return result;
}

// fight-owner, shaped as the live case field-off-node: quest 15 at 6 of 8 Kobold Workers (257), an order at node A
// whose own worker is not up, the bot 60 yards from the node's point (inside the arrival, reach plus 50 yards) among a
// neighbouring node's workers
void FightOwner()
{
    std::vector<FieldSpawn> const spawns =
        Numbered({MakeSpawn(FieldKind::Creature, 257, MAP_A, 30.0f, 0.0f),    // 1: A's, not up
                  MakeSpawn(FieldKind::Creature, 257, MAP_A, 0.0f, 60.0f)});  // 2: B's
    Members members;
    Hold(members, NODE_A, spawns, {0});
    Hold(members, NODE_B, spawns, {1});
    NodeTargets const targets = Plant(spawns, members);
    X::NodeView const view = X::ViewOf(&targets);
    std::vector<Need> const needs = {MakeNeed(15, 0, NeedKind::Kill, {{FieldKind::Creature, 257, 1.0f}}, 2)};
    QuestOrderRun run;
    run.order = X::FieldOrder(view, needs, MAP_A, NODE_A, 0.0f, 0.0f, 0.0f, 5.0f);
    run.open = X::Open(needs);
    Check(run.order.expected.size() == 1 && run.open.size() == 1 && run.open[0].left == 2,
          "fight-owner: the order expects quest 15's kills, two left");
    X::Candidate const worker{
        0,   FieldKind::Creature, 2, MAP_A, spawns[1].x, spawns[1].y, TargetJudgement::Unasked, spawns[1].guid, 257,
        1.0f};
    std::uint32_t const stay = 5 * 60;
    std::uint32_t const look = X::LOOK_MS / 1000;
    std::uint32_t const tick = TICK_MS / 1000;
    float const arrive = X::ArriveYards(run.order, view, false);
    float const at = 60.0f;  // the bot's distance to the node's point

    // The rule itself
    QuestOrderRun started = run;
    started.startedAt = 1000;
    started.arriveYards = arrive;
    QuestOrderRun arrived = started;
    arrived.arrivedAt = 2000;
    QuestOrderRun atNpcs = arrived;
    atNpcs.order.word = QuestOrderWord::HandIn;
    QuestOrderRun onWay = arrived;
    onWay.order = X::WayOrder(MAP_A, 0.0f, 0.0f, 0.0f, 30.0f);
    Check(arrive == X::REACH_YARDS + 50.0f && X::ChoosesFights(arrived, MAP_A, NOWHERE_YARDS) &&
              X::ChoosesFights(started, MAP_A, arrive) && !X::ChoosesFights(started, MAP_A, arrive + 0.5f) &&
              !X::ChoosesFights(arrived, MAP_B, 0.0f) && !X::ChoosesFights(started, MAP_B, 0.0f) &&
              !X::ChoosesFights(atNpcs, MAP_A, 0.0f) && !X::ChoosesFights(onWay, MAP_A, 0.0f),
          "fight-owner: a field order chooses the next fight at its place, on its map: once arrived wherever the bot "
          "works, and before the executor's mark within the arrival's yards of its aim; not on the walk to it (a "
          "new aim forgets the arrival), not on another map, never a way or an order at NPCs (mutant: every running "
          "order)");

    // The live case: the order takes the neighbour's workers and ends done at the second kill
    OwnerEnd const done = OwnerTicks(run, view, {{worker}}, GrindRule::Place, at, 900);
    Check(done.end == QuestOrderEnd::Done && done.seconds <= 2 * tick && done.grindFights == 0 && done.left == 0,
          "fight-owner: in a dense field the order kills its two workers and ends done, grind begins no fight (" +
              Name(done.end) + " at " + std::to_string(done.seconds) + " s, " + std::to_string(done.grindFights) +
              " grind fights)");
    OwnerEnd const starved = OwnerTicks(run, view, {{worker}}, GrindRule::Ranks, at, 900);
    Check(!starved.end && starved.execTicks == 0 && starved.left == 0 && starved.grindFights > 0,
          "fight-owner (mutant, the ranks alone): grind takes every tick, the quest completes by its kills and the "
          "executor never ticks: no credit noted, no end in 15 minutes (" +
              Name(starved.end) + ", " + std::to_string(starved.execTicks) + " executor ticks)");
    OwnerEnd const unmarked = OwnerTicks(run, view, {{worker}}, GrindRule::Mark, at, 900);
    Check(!unmarked.end && unmarked.execTicks == 0 && unmarked.grindFights > 0,
          "fight-owner (mutant, the executor's mark alone): an order begun among grind's kinds never gets the tick "
          "that marks its arrival (" +
              Name(unmarked.end) + ", " + std::to_string(unmarked.execTicks) + " executor ticks)");

    // No target, a wait, a stay: with grind's kinds all round, the order still reaches its own end, the executor
    // ticking at every tick, and the bot is without a pick no longer than the look time
    OwnerEnd const empty = OwnerTicks(run, view, {{}, true, false}, GrindRule::Place, at, 900);
    OwnerEnd const feared = OwnerTicks(run, view, {{worker}, true, true, true, true}, GrindRule::Place, at, 900);
    OwnerEnd const busy = OwnerTicks(run, view, {{worker}, true, true, false}, GrindRule::Place, at, 900);
    Check(empty.end == QuestOrderEnd::Dry && empty.seconds == look && empty.execTicks == look / tick + 1 &&
              empty.grindFights == 0 && feared.end == QuestOrderEnd::Danger && feared.seconds == look &&
              feared.grindFights == 0 && busy.end == QuestOrderEnd::Time && busy.seconds == stay &&
              busy.execTicks == stay / tick + 1 && busy.grindFights == 0,
          "fight-owner: every end is reached while the order chooses: with no target in sight dry after the look "
          "time, with each one left by awareness danger, with a target it never gets down time at its stay (" +
              Name(empty.end) + " at " + std::to_string(empty.seconds) + " s, " + Name(feared.end) + " at " +
              std::to_string(feared.seconds) + " s, " + Name(busy.end) + " at " + std::to_string(busy.seconds) + " s)");
    QuestOrderRun replaced = run;
    replaced.replaced = true;
    OwnerEnd const taken = OwnerTicks(replaced, view, {{worker}}, GrindRule::Place, at, 900);
    OwnerEnd const held = OwnerTicks(replaced, view, {{worker}}, GrindRule::Ranks, at, 900);
    Check(taken.end == QuestOrderEnd::Replaced && taken.seconds == 0 && !held.end,
          "fight-owner: an order a newer one asks for ends at its next tick (mutant: never, grind holds the bot)");

    // The choice goes back with the order: the next order's run, its aim beyond its arrival's yards, does not hold
    // it, so grind's own rule holds from the end's tick on; the bot is never left with neither picker
    QuestOrderRun next;
    next.order = run.order;
    next.startedAt = 5000 + (empty.seconds + tick) * 1000;
    next.arriveYards = arrive;
    Check(!X::ChoosesFights(next, MAP_A, arrive + 100.0f) && empty.seconds <= stay && feared.seconds <= stay &&
              busy.seconds <= stay,
          "fight-owner: the order keeps the choice no longer than its stay after the arrival, and an order that "
          "follows at another place does not hold it on its walk");
}

// field-above: a level 7 bot among the gnolls of quest 102 (Riverpaw levels 15 to 20 in the field). QS16a: what the
// bot leaves is awareness's answer, no level rule of the executor's: each gnoll left (strong), no pick, the end danger
// after the look time, no credit; the same gnolls taken (the bot ten levels later) are picked; one unknown answer
// among the left makes no danger of its own
void FieldAbove()
{
    float const x = -11161.7f;
    float const y = 845.0f;
    std::vector<FieldSpawn> spawns;
    std::vector<std::pair<std::uint32_t, std::uint8_t>> const gnolls = {
        {98, 17}, {124, 15}, {125, 19}, {452, 16}, {453, 18}};
    for (std::size_t i = 0; i < gnolls.size(); ++i)
        spawns.push_back(MakeSpawn(FieldKind::Creature, gnolls[i].first, MAP_A, x + 20.0f * static_cast<float>(i),
                                   y - 15.0f * static_cast<float>(i)));
    Members members;
    for (std::size_t i = 0; i < spawns.size(); ++i)
    {
        spawns[i].guid = static_cast<std::uint32_t>(100 + i);
        Hold(members, NODE_A, spawns, {i});
    }
    NodeTargets const targets = Plant(spawns, members);
    X::NodeView const view = X::ViewOf(&targets);
    std::vector<NeedSource> sources;
    for (auto const& [entry, level] : gnolls)
        sources.push_back({FieldKind::Creature, entry, 0.8f});
    std::vector<Need> const needs = {MakeNeed(102, 0, NeedKind::Loot, sources, 8)};
    QuestOrderRun run;
    run.order = X::FieldOrder(view, needs, MAP_A, NODE_A, x, y, 0.0f, 5.0f);
    run.open = X::Open(needs);
    Check(run.order.expected.size() == 1, "field-above: quest 102's paws are expected at the camp");
    std::vector<X::Candidate> candidates;
    for (std::size_t i = 0; i < gnolls.size(); ++i)
        candidates.push_back({0, FieldKind::Creature, 100 + i, MAP_A, x + 20.0f * static_cast<float>(i),
                              y - 15.0f * static_cast<float>(i), TargetJudgement::Unasked, spawns[i].guid});
    X::PickAsk const ask{x, y};
    QuestOrderRun const fresh = run;
    auto const strong = [](X::Candidate const&) { return TargetJudgement::Left; };
    auto const [end, seconds] = TickAtPlace(run, candidates, view, ask, 600, {}, strong);
    Check(end == QuestOrderEnd::Danger && seconds == X::LOOK_MS / 1000 && run.refused > 0,
          "field-above: a bot whose every gnoll is left ends danger after the look time (" + Name(end) + " at " +
              std::to_string(seconds) + " s, " + std::to_string(run.refused) + " left)");
    Check(X::QuestsCredited(run.marks) == 0 && run.placeCredits == 0, "field-above: no credit");
    Check(X::OutcomeOf(QuestOrderEnd::Danger) == StatusEnd::Outcome::TimedOut &&
              std::string(X::RowSource(QuestOrderWord::Field, QuestOrderEnd::Danger)) == "field:danger" &&
              !X::GivesUpTakes(QuestOrderEnd::Danger),
          "field-above: danger writes no failure row (TimedOut, not StatusEnd's Danger), its row field:danger, and "
          "gives up no take");
    std::vector<X::Candidate> look = candidates;
    std::size_t asked = 0;
    std::optional<std::size_t> const taken = X::PickJudged(look, fresh.open, fresh.order, view, ask,
                                                           [&asked](X::Candidate const&)
                                                           {
                                                               ++asked;
                                                               return TargetJudgement::Take;
                                                           });
    Check(taken.has_value() && asked == 1,
          "field-above: the same gnolls taken (the bot ten levels later) are picked, the nearest asked once");
    // the nearest two left, the third not in the picture, the rest taken: the pick is the fourth; an unknown one
    // never counts as left
    QuestOrderRun mixed = fresh;
    look = candidates;
    std::optional<std::size_t> const fourth = X::PickJudged(look, mixed.open, mixed.order, view, ask,
                                                            [&mixed](X::Candidate const& candidate)
                                                            {
                                                                TargetJudgement const answer =
                                                                    candidate.guid < 102    ? TargetJudgement::Left
                                                                    : candidate.guid == 102 ? TargetJudgement::Unknown
                                                                                            : TargetJudgement::Take;
                                                                X::NoteJudged(mixed, answer, 9000);
                                                                return answer;
                                                            });
    Check(fourth == std::optional<std::size_t>{3} && mixed.refused == 2 && mixed.lastLeft == 9000 &&
              look[2].judged == TargetJudgement::Unknown && look[4].judged == TargetJudgement::Unasked,
          "field-above: the nearest not left is picked, nearest first; two left count, the unknown does not, the "
          "farther one is never asked");
    QuestOrderRun unknown = fresh;
    auto const [unknownEnd, unknownSeconds] = TickAtPlace(unknown, candidates, view, ask, 600, {},
                                                          [](X::Candidate const&) { return TargetJudgement::Unknown; });
    Check(unknownEnd == QuestOrderEnd::Dry && unknown.refused == 0 && unknown.lastLeft == 0,
          "field-above: gnolls the picture does not hold end dry, none counted left (" + Name(unknownEnd) + ")");
    // one live takeable gnoll among the left: always a find, so neither danger nor dry
    QuestOrderRun one = fresh;
    auto const [oneEnd, oneSeconds] =
        TickAtPlace(one, candidates, view, ask, 240, {}, [](X::Candidate const& candidate)
                    { return candidate.guid == 104 ? TargetJudgement::Take : TargetJudgement::Left; });
    Check(!oneEnd && one.refused > 0,
          "field-above: one takeable gnoll among the left keeps the order working within its stay (" + Name(oneEnd) +
              ")");
    // a left target before the quiet began (then a find) is no danger: the quiet's own looks decide
    QuestOrderRun late = fresh;
    late.startedAt = 1000;
    late.arrivedAt = 1000;
    X::NoteJudged(late, TargetJudgement::Left, 2000);
    late.lastFound = 3000;
    Check(X::End(late, 3000 + X::LOOK_MS, false) == QuestOrderEnd::Dry &&
              (X::NoteJudged(late, TargetJudgement::Left, 4000), X::End(late, 3000 + X::LOOK_MS, false)) ==
                  QuestOrderEnd::Danger &&
              !X::NoteJudged(late, TargetJudgement::Unknown, 5000) && late.lastLeft == 4000,
          "field-above: only a target left since the quiet began makes the quiet end danger");
}

// Questing-2 QS25a, the member test (QS.16, QS.23): node A's point at (0, 0). A spawn node A holds 120 yards from its
// point is the order's; a spawn only node B holds, 40 yards from the point, is not, nor one no node holds beside it;
// a summoned target is the order's within the reach and not beyond; an order at no node, or one without a dataset,
// takes by the reach alone; before the arrival the way's allowance takes what lies on the way. Expect reads the node's
// rows as the route does (NodesOfNeed): a need whose source node A holds, a hand-in whose ender it holds (first), a
// need at its places when no node holds a source; not one only node B holds, a wide one, one whose source no node
// holds. The NPC spots and the ender test ask the same rule. Questing-3 QT29: the member test takes a field order's
// targets before its arrival only; SeenTargets holds the rule after it
void NodeMembers()
{
    std::vector<FieldSpawn> const spawns =
        Numbered({MakeSpawn(FieldKind::Creature, 40, MAP_A, 120.0f, 0.0f),   // 1: A's, 120 yards off
                  MakeSpawn(FieldKind::Creature, 41, MAP_A, 0.0f, 40.0f),    // 2: B's alone, 40 yards off
                  MakeSpawn(FieldKind::Object, 42, MAP_A, -30.0f, 0.0f),     // 3: A's object
                  MakeSpawn(FieldKind::Creature, 43, MAP_A, 20.0f, 20.0f),   // 4: an ender A holds
                  MakeSpawn(FieldKind::Creature, 44, MAP_A, 10.0f, 0.0f)});  // 5: no node's
    Members members;
    Hold(members, NODE_A, spawns, {0, 2, 3});
    Hold(members, NODE_B, spawns, {0, 1});
    NodeTargets const targets = Plant(spawns, members, {{NODE_A, FIRST_TRIGGER + 1}});
    X::NodeView const view = X::ViewOf(&targets);
    QuestOrder order;
    order.word = QuestOrderWord::Field;
    order.mapId = MAP_A;
    order.node = NODE_A;
    order.cell = FieldCellKeyAt(MAP_A, 0.0f, 0.0f);
    auto const of = [](QuestOrder const& at, X::NodeView const& v, FieldKind kind, std::uint32_t spawn, float x,
                       float y) { return X::AtPlace(at, v, kind, spawn, MAP_A, x, y); };
    Check(view.reachYards == REACH && of(order, view, FieldKind::Creature, 1, 120.0f, 0.0f) &&
              !of(order, view, FieldKind::Creature, 2, 0.0f, 40.0f) &&
              !of(order, view, FieldKind::Creature, 5, 10.0f, 0.0f) &&
              of(order, view, FieldKind::Object, 3, -30.0f, 0.0f) &&
              !of(order, view, FieldKind::Creature, 3, -30.0f, 0.0f),
          "node-members: a member of the order's node 120 yards from its point is the order's; a spawn of another node "
          "40 yards from it is not, nor one no node holds beside the point; the kind is part of the key (mutant: "
          "AtPlace by the reach)");
    Check(of(order, view, FieldKind::Creature, 0, 0.0f, 99.0f) &&
              of(order, view, FieldKind::Object, 0, -60.0f, -60.0f) &&
              !of(order, view, FieldKind::Creature, 0, 0.0f, 101.0f) &&
              !X::AtPlace(order, view, FieldKind::Creature, 0, MAP_B, 0.0f, 10.0f),
          "node-members: a summoned target within the reach of the node's point is the order's; beyond it, or on "
          "another map, it is not");
    QuestOrder atPoint = order;
    atPoint.node = 0;
    Check(of(atPoint, view, FieldKind::Creature, 2, 0.0f, 40.0f) &&
              !of(atPoint, view, FieldKind::Creature, 1, 120.0f, 0.0f) &&
              of(order, NO_NODES, FieldKind::Creature, 2, 0.0f, 40.0f) &&
              !of(order, NO_NODES, FieldKind::Creature, 1, 120.0f, 0.0f),
          "node-members: an order at no node, and one without a dataset, take by the reach alone");
    QuestOrder way = order;
    way.allowanceYards = 30.0f;
    X::PickAsk const walking{-300.0f, 0.0f, true};
    X::PickAsk const arrived{0.0f, 0.0f, false};
    Check(X::OnOrder(way, view, walking, FieldKind::Creature, 2, MAP_A, -150.0f, 5.0f) &&
              !X::OnOrder(order, view, walking, FieldKind::Creature, 2, MAP_A, -150.0f, 5.0f) &&
              X::OnOrder(order, view, walking, FieldKind::Creature, 1, MAP_A, 120.0f, 0.0f) &&
              X::OnOrder(way, view, arrived, FieldKind::Creature, 1, MAP_A, 120.0f, 0.0f),
          "node-members: on the way the allowance takes a spawn of another node, without an allowance the walk takes "
          "the members only; a member is taken at the place");
    std::vector<QuestOrderOpen> const open = {{50, 0, 3}};
    std::vector<X::Candidate> const candidates = {
        {0, FieldKind::Creature, 0, MAP_A, 0.0f, 40.0f, TargetJudgement::Unasked, spawns[1].guid},
        {0, FieldKind::Creature, 0, MAP_A, 120.0f, 0.0f, TargetJudgement::Unasked, spawns[0].guid}};
    Check(X::Pick(candidates, open, order, view, walking) == std::size_t{1} &&
              !X::Pick(std::span<X::Candidate const>(candidates).first(1), open, order, view, walking),
          "node-members: on the walk the member is picked, not the spawn of another node, nearer the point or not");

    Need wide = MakeNeed(54, 0, NeedKind::Loot, {{FieldKind::Creature, 40, 0.1f}}, 5);
    wide.wide = true;
    Need atPlaces = MakeNeed(55, 0, NeedKind::Explore, {{FieldKind::Creature, 99, 1.0f}}, 1);
    atPlaces.places.push_back({MAP_A, 0.0f, 0.0f, 10.0f, FIRST_TRIGGER + 1, {}});
    std::vector<Need> const needs = {MakeNeed(50, 0, NeedKind::Kill, {{FieldKind::Creature, 40, 1.0f}}, 3),
                                     MakeNeed(51, 0, NeedKind::Kill, {{FieldKind::Creature, 41, 1.0f}}, 2),
                                     MakeNeed(52, 1, NeedKind::Chest, {{FieldKind::Object, 42, 1.0f}}, 1),
                                     MakeNeed(53, HAND_IN, NeedKind::HandIn, {{FieldKind::Creature, 43, 1.0f}}, 1),
                                     wide,
                                     atPlaces,
                                     MakeNeed(56, 0, NeedKind::Kill, {{FieldKind::Creature, 44, 1.0f}}, 2)};
    QuestOrder const field = X::FieldOrder(view, needs, MAP_A, NODE_A, 0.0f, 0.0f, 12.5f, 5.0f);
    std::vector<QuestOrderNeed> const want = {{53, HAND_IN, 1}, {50, 0, 3}, {52, 1, 1}, {55, 0, 1}};
    bool credits = field.expected.size() == want.size();
    for (std::size_t at = 0; credits && at < want.size(); ++at)
        credits = field.expected[at] == want[at] && field.expected[at].credits == want[at].credits;
    Check(credits && field.node == NODE_A && field.z == 12.5f && field.cell == FieldCellKeyAt(MAP_A, 0.0f, 0.0f) &&
              field.word == QuestOrderWord::Field && field.end == QuestOrderEnd::Done,
          "node-members: a field order at a node expects the hand-in whose ender it holds first, the needs whose "
          "sources it holds and the one at its places, all their credits; not another node's, a wide one, nor one no "
          "node holds; it names the node and its height");
    Check(X::FieldOrder(view, needs, MAP_A, 0, 0.0f, 0.0f, 0.0f, 5.0f).expected.empty() &&
              X::FieldOrder(NO_NODES, needs, MAP_A, NODE_A, 0.0f, 0.0f, 0.0f, 5.0f).expected.empty(),
          "node-members: an order at no node, or without a dataset, expects nothing");

    std::vector<QuestOrderOpen> const ready = {{53, HAND_IN, 1}};
    std::vector<X::NpcSpot> const spots = {{53, HAND_IN, 0.0f, 40.0f, 0.0f, spawns[1].guid, false},
                                           {53, HAND_IN, 120.0f, 0.0f, 0.0f, spawns[0].guid, false}};
    QuestOrder handIn = order;
    handIn.expected = {{53, HAND_IN, 1}};
    Check(X::NearestSpot(handIn, view, ready, spots, 0.0f, 0.0f) == std::size_t{1} &&
              X::EnderElsewhere(handIn, view, spots, 53, 0.0f, 40.0f) &&
              !X::EnderElsewhere(handIn, view, spots, 53, 118.0f, 0.0f) &&
              !X::NearestSpot(handIn, view, ready, std::span<X::NpcSpot const>(spots).first(1), 0.0f, 0.0f) &&
              !X::EnderElsewhere(handIn, view, std::span<X::NpcSpot const>(spots).first(1), 53, 0.0f, 0.0f),
          "node-members: the NPC spot is the member 120 yards off, not another node's 40 yards off; the ender stands "
          "elsewhere while the bot is not at the member; with another node's spot alone there is none");
}

// Questing-3 QT29 (QT.12, QT.15), the exit's cases. Node A's point at (0, 0): its member stands 120 yards off, a spawn
// only node B holds 40 yards off, one no node holds beside the point. Once arrived the field order takes all three and
// picks by worth per second with the walk counted: of two of equal worth the nearer, whichever node holds it. Before
// the arrival, on a way and at NPCs the place's rule stays. The order still ends: the stay's time however many targets
// it finds, the look time with none in sight. Working is a field order with a target or a find within the look time;
// a quest that turned ready is named at one tick only
void SeenTargets()
{
    std::vector<FieldSpawn> const spawns =
        Numbered({MakeSpawn(FieldKind::Creature, 40, MAP_A, 120.0f, 0.0f),   // 1: A's, 120 yards off
                  MakeSpawn(FieldKind::Creature, 40, MAP_A, 0.0f, 40.0f),    // 2: B's alone, 40 yards off
                  MakeSpawn(FieldKind::Creature, 40, MAP_A, 10.0f, 0.0f)});  // 3: no node's
    Members members;
    Hold(members, NODE_A, spawns, {0});
    Hold(members, NODE_B, spawns, {1});
    NodeTargets const targets = Plant(spawns, members);
    X::NodeView const view = X::ViewOf(&targets);
    QuestOrder order;
    order.word = QuestOrderWord::Field;
    order.mapId = MAP_A;
    order.node = NODE_A;
    order.cell = FieldCellKeyAt(MAP_A, 0.0f, 0.0f);
    order.minutes = 5.0f;
    X::PickAsk const arrived{0.0f, 0.0f, false};
    X::PickAsk const walking{-300.0f, 0.0f, true};
    auto const of = [&spawns](std::size_t at, float value = 1.0f, std::uint32_t mapId = MAP_A)
    {
        return X::Candidate{0,
                            FieldKind::Creature,
                            at + 1,
                            mapId,
                            spawns[at].x,
                            spawns[at].y,
                            TargetJudgement::Unasked,
                            spawns[at].guid,
                            40,
                            value};
    };
    auto const pick = [&](std::vector<X::Candidate> const& candidates, std::vector<QuestOrderOpen> const& needs,
                          X::PickAsk const& ask) { return X::Pick(candidates, needs, order, view, ask); };
    std::vector<QuestOrderOpen> const open = {{50, 0, 3}};
    Check(pick({of(1)}, open, arrived) == std::size_t{0} && pick({of(2)}, open, arrived) == std::size_t{0} &&
              !X::AtPlace(order, view, FieldKind::Creature, spawns[1].guid, MAP_A, 0.0f, 40.0f) &&
              !X::AtPlace(order, view, FieldKind::Creature, spawns[2].guid, MAP_A, 10.0f, 0.0f),
          "seen-targets: after the arrival a target of an open need that no node holds for the order is taken, another "
          "node's and no node's (mutant: the member test after the arrival)");
    Check(!pick({of(1)}, open, walking) && !pick({of(2)}, open, walking) &&
              pick({of(1), of(0)}, open, walking) == std::size_t{1},
          "seen-targets: before the arrival the place's rule stays: the member is taken, the others are not");
    std::vector<QuestOrderOpen> const closed = {{50, 0, 0}};
    std::vector<QuestOrderOpen> refused = open;
    refused[0].refusals = X::STAND_REFUSALS;
    X::Candidate left = of(1);
    left.judged = TargetJudgement::Left;
    Check(!pick({of(1, 1.0f, MAP_B)}, open, arrived) && !pick({of(1)}, closed, arrived) &&
              !pick({of(1)}, refused, arrived) && !pick({left}, open, arrived),
          "seen-targets: never a target on another map, of a closed need, of a need whose stand points were refused, "
          "or one awareness leaves");
    X::PickAsk const byMember{100.0f, 0.0f, false};
    Check(pick({of(0), of(1)}, open, arrived) == std::size_t{1} &&
              pick({of(0), of(1)}, open, byMember) == std::size_t{0} &&
              pick({of(0, 10.0f), of(1)}, open, arrived) == std::size_t{0},
          "seen-targets: of two targets of equal worth the nearer is picked, whichever node holds it (another node's "
          "at 40 yards before the member at 120, the member at 20 before the other at 108); one worth ten times as "
          "much wins over the walk (Pick as QS.25)");
    QuestOrder const way = X::WayOrder(MAP_A, 0.0f, 0.0f, 0.0f, 30.0f);
    QuestOrder handIn = order;
    handIn.word = QuestOrderWord::HandIn;
    Check(!X::OnOrder(way, view, arrived, FieldKind::Creature, 0, MAP_A, -150.0f, 5.0f) &&
              !X::OnOrder(handIn, view, arrived, FieldKind::Creature, spawns[1].guid, MAP_A, 0.0f, 40.0f) &&
              X::OnOrder(order, view, arrived, FieldKind::Creature, 0, MAP_A, -150.0f, 5.0f) &&
              !X::OnOrder(order, view, arrived, FieldKind::Creature, 0, MAP_B, 0.0f, 10.0f),
          "seen-targets: a way after its arrival and an order at NPCs keep the place's rule where the field order "
          "takes the target (mutant: every arrived order takes all)");
    QuestOrder atPoint = order;
    atPoint.node = 0;
    Check(X::OffPlace(order, view, arrived, FieldKind::Creature, spawns[1].guid, MAP_A, 0.0f, 40.0f) &&
              X::OffPlace(order, view, arrived, FieldKind::Creature, spawns[2].guid, MAP_A, 10.0f, 0.0f) &&
              !X::OffPlace(order, view, arrived, FieldKind::Creature, spawns[0].guid, MAP_A, 120.0f, 0.0f) &&
              !X::OffPlace(order, view, walking, FieldKind::Creature, spawns[1].guid, MAP_A, 0.0f, 40.0f) &&
              !X::OffPlace(order, view, arrived, FieldKind::Creature, spawns[1].guid, MAP_B, 0.0f, 40.0f) &&
              !X::OffPlace(way, view, arrived, FieldKind::Creature, 0, MAP_A, -150.0f, 5.0f) &&
              !X::OffPlace(handIn, view, arrived, FieldKind::Creature, spawns[1].guid, MAP_A, 0.0f, 40.0f) &&
              X::OffPlace(atPoint, view, arrived, FieldKind::Creature, spawns[0].guid, MAP_A, 120.0f, 0.0f) &&
              !X::OffPlace(atPoint, view, arrived, FieldKind::Creature, spawns[1].guid, MAP_A, 0.0f, 40.0f),
          "off-node row: the targets only an arrived field order takes: another node's and no node's, not a member, "
          "none before the arrival, on a way or at NPCs; at no node those beyond the reach");

    // Every order ends, whatever it finds off its node
    auto const stays = [&](std::vector<X::Candidate> const& candidates, bool leaves)
    {
        QuestOrderRun run;
        run.order = order;
        run.order.expected = {{50, 0, 3}};
        run.open = open;
        std::function<TargetJudgement(X::Candidate const&)> judge;
        if (leaves)
            judge = [](X::Candidate const&) { return TargetJudgement::Left; };
        return TickAtPlace(run, candidates, view, arrived, 900, {}, judge);
    };
    auto const [busyEnd, busySeconds] = stays({of(1)}, false);
    auto const [emptyEnd, emptySeconds] = stays({}, false);
    auto const [fearedEnd, fearedSeconds] = stays({of(1)}, true);
    Check(busyEnd == QuestOrderEnd::Time && busySeconds == 5 * 60 && emptyEnd == QuestOrderEnd::Dry &&
              emptySeconds == X::LOOK_MS / 1000 && fearedEnd == QuestOrderEnd::Danger &&
              fearedSeconds == X::LOOK_MS / 1000,
          "seen-targets: every order ends: one that finds a target no node holds for it at every look ends time when "
          "its stay has passed since the arrival (mutant: the stay waits while it finds); with none in sight dry "
          "after the look time, with each one left by awareness danger (" +
              Name(busyEnd) + " at " + std::to_string(busySeconds) + " s, " + Name(emptyEnd) + " at " +
              std::to_string(emptySeconds) + " s, " + Name(fearedEnd) + " at " + std::to_string(fearedSeconds) + " s)");

    // QT.15: the working order
    QuestOrderRun run;
    run.order = order;
    bool const held = !X::Working(run, 1000, false) && X::Working(run, 1000, true);
    run.lastFound = 5000;
    bool const found = X::Working(run, 5000 + X::LOOK_MS - 1, false) && !X::Working(run, 5000 + X::LOOK_MS, false) &&
                       X::Working(run, 5000 + X::LOOK_MS, true);
    std::uint32_t const late = 0xFFFFFFF0u;  // the find before a wrap of the clock
    run.lastFound = late;
    bool const wraps = X::Working(run, 100, false) && !X::Working(run, late + X::LOOK_MS, false);
    QuestOrderRun atNpcs = run;
    atNpcs.order.word = QuestOrderWord::HandIn;
    QuestOrderRun onWay = run;
    onWay.order = way;
    bool const fieldOnly = !X::Working(atNpcs, 100, true) && !X::Working(onWay, 100, true);
    Check(held && found && wraps && fieldOnly,
          "working: a field order that holds a target, or found one within the look time (across a wrap of the "
          "clock); with neither it is not, nor is a way or an order at NPCs (mutant: every running order works)");

    // QT.15: a quest that turns complete during an order is named once (its QuestReady row, its plan asked)
    std::set<std::uint32_t> readyQuests = {17, 18};  // a ready quest held from the start, a take's quest
    auto const ready = [&readyQuests](std::uint32_t quest) { return readyQuests.count(quest) > 0; };
    std::vector<Need> needs = {MakeNeed(15, 0, NeedKind::Kill, {{FieldKind::Creature, 40, 1.0f}}, 2),
                               MakeNeed(15, 1, NeedKind::Kill, {{FieldKind::Creature, 41, 1.0f}}, 1),
                               MakeNeed(16, 0, NeedKind::Kill, {{FieldKind::Creature, 42, 1.0f}}, 4),
                               MakeNeed(17, HAND_IN, NeedKind::HandIn, {{FieldKind::Creature, 43, 1.0f}}, 1)};
    auto const count = [&needs]()
    {
        std::vector<QuestOrderOpen> counted = X::Open(needs);
        counted.push_back({18, TAKE, 1});
        return counted;
    };
    std::vector<QuestOrderOpen> counted = count();
    std::vector<std::uint32_t> named;
    std::size_t asks = 0;
    std::size_t stale = 0;  // what a tick without the count would name again
    for (int tick = 0; tick < 6; ++tick)
    {
        if (tick == 2)
            readyQuests.insert(15);  // its last kill
        std::vector<std::uint32_t> const turned = X::TurnedReady(counted, ready);
        if (turned.empty())
            continue;
        ++asks;
        named.insert(named.end(), turned.begin(), turned.end());
        stale += X::TurnedReady(counted, ready).size();
        // the count that follows (CountOrder): the ready quest's objectives are closed, its hand-in is open
        needs[0].left = 0;
        needs[1].left = 0;
        needs.push_back(MakeNeed(15, HAND_IN, NeedKind::HandIn, {{FieldKind::Creature, 43, 1.0f}}, 1));
        counted = count();
    }
    Check(asks == 1 && named == std::vector<std::uint32_t>{15} && stale == 1,
          "ready: a quest that turns complete during an order is named once, at the tick of its completion, though "
          "two of its objectives were open; a ready quest held from the start and a take are never named (mutant: "
          "named at every tick while it is ready, which the count's order prevents)");
}

// field-two: quests 18 (bandanas from Defias Thugs) and 3904 (Milly's Harvest buckets) in the Northshire vineyard,
// its node's members; a ready quest whose ender stands at the abbey (held by the abbey's node) is not expected.
// The order works both and ends done with credits of two quests
void FieldTwo()
{
    float const x = -9058.0f;
    float const y = -346.0f;
    std::vector<FieldSpawn> spawns;
    for (int i = 0; i < 6; ++i)
    {
        spawns.push_back(MakeSpawn(FieldKind::Creature, 38, MAP_A, x + 9.0f * static_cast<float>(i), y + 7.0f));
        spawns.push_back(MakeSpawn(FieldKind::Object, 161557, MAP_A, x - 11.0f * static_cast<float>(i), y - 5.0f));
    }
    spawns.push_back(MakeSpawn(FieldKind::Creature, 197, MAP_A, -8902.6f, -162.6f));  // an ender at the abbey
    spawns = Numbered(std::move(spawns));
    Members members;
    for (std::size_t i = 0; i + 1 < spawns.size(); ++i)
        Hold(members, NODE_A, spawns, {i});
    Hold(members, NODE_B, spawns, {spawns.size() - 1});
    NodeTargets const targets = Plant(spawns, members);
    X::NodeView const view = X::ViewOf(&targets);
    std::vector<Need> const needs = {MakeNeed(18, 0, NeedKind::Loot, {{FieldKind::Creature, 38, 0.6f}}, 8),
                                     MakeNeed(3904, 0, NeedKind::Chest, {{FieldKind::Object, 161557, 1.0f}}, 8),
                                     MakeNeed(33, HAND_IN, NeedKind::HandIn, {{FieldKind::Creature, 197, 1.0f}}, 1)};
    QuestOrderRun run;
    run.order = X::FieldOrder(view, needs, MAP_A, NODE_A, x, y, 0.0f, 15.0f);
    run.open = X::Open(needs);
    Check(run.order.expected.size() == 2 && run.order.cell == FieldCellKeyAt(MAP_A, x, y) &&
              run.order.word == QuestOrderWord::Field && run.order.end == QuestOrderEnd::Done,
          "field-two: both quests expected at the vineyard, not the hand-in");
    run.startedAt = 1000;
    run.arrivedAt = 1000;
    std::uint32_t now = 1000;
    std::uint32_t progress18 = 0;
    std::uint32_t progress3904 = 0;
    X::Note(run.marks, 18, 0);
    X::Note(run.marks, 3904, 0);
    std::optional<QuestOrderEnd> end;
    for (int tick = 0; tick < 200 && !end; ++tick, now += TICK_MS)
    {
        std::vector<X::Candidate> const candidates = {
            {0, FieldKind::Creature, 0, MAP_A, x + 5.0f, y + 7.0f, TargetJudgement::Unasked, spawns[0].guid},
            {1, FieldKind::Object, 0, MAP_A, x - 3.0f, y - 5.0f, TargetJudgement::Unasked, spawns[1].guid}};
        X::PickAsk const ask{x + (tick % 2 ? -8.0f : 8.0f), y};
        std::optional<std::size_t> const pick = X::Pick(candidates, run.open, run.order, view, ask);
        if (pick)
        {
            run.lastFound = now;
            QuestOrderOpen& need = run.open[candidates[*pick].need];
            if (need.left)
            {
                --need.left;
                run.placeCredits += X::Note(run.marks, need.quest, need.quest == 18 ? ++progress18 : ++progress3904);
            }
        }
        end = X::End(run, now, pick.has_value());
    }
    Check(end == QuestOrderEnd::Done && X::QuestsCredited(run.marks) == 2 && run.placeCredits == 16,
          "field-two: done with 16 credits of two quests (" + Name(end) + ", " +
              std::to_string(X::QuestsCredited(run.marks)) + " quests)");
    Check(std::string(X::RowSource(run.order.word, QuestOrderEnd::Done)) == "field:done",
          "field-two: the row's source");
}

// field-dry: a quest whose sources another node holds (quest 102's gnolls) and an order at the abbey's node: nothing
// expected, so never done; dry after the look time, never before
void FieldDry()
{
    std::vector<FieldSpawn> const spawns = Numbered({MakeSpawn(FieldKind::Creature, 98, MAP_A, -11161.0f, 845.0f),
                                                     MakeSpawn(FieldKind::Creature, 6, MAP_A, -8903.0f, -150.0f)});
    Members members;
    Hold(members, NODE_B, spawns, {0});
    Hold(members, NODE_A, spawns, {1});
    NodeTargets const targets = Plant(spawns, members);
    X::NodeView const view = X::ViewOf(&targets);
    std::vector<Need> const needs = {MakeNeed(102, 0, NeedKind::Loot, {{FieldKind::Creature, 98, 0.8f}}, 8)};
    QuestOrderRun run;
    run.order = X::FieldOrder(view, needs, MAP_A, NODE_A, -8903.0f, -163.0f, 0.0f, 10.0f);
    run.open = X::Open(needs);
    Check(run.order.expected.empty(), "field-dry: nothing expected at the abbey");
    Check(!X::End(run, 5000, false).has_value() || run.arrivedAt, "field-dry: no end before the arrival");
    X::PickAsk const ask{-8903.0f, -163.0f};
    auto const [end, seconds] = TickAtPlace(run, {}, view, ask, 600);
    Check(end == QuestOrderEnd::Dry && seconds == X::LOOK_MS / 1000,
          "field-dry: dry after the look time, not done at once (" + Name(end) + " at " + std::to_string(seconds) +
              " s)");
    Check(X::OutcomeOf(QuestOrderEnd::Dry) == StatusEnd::Outcome::TimedOut, "field-dry: its outcome writes no failure");
}

// Groups-guilds WS18g (WS.65): a member that waits at its group's service stop (a way, end Time, nothing expected)
// waits its stay out at the place: no quiet ends it dry before (mutant: the quiet's dry end, a failed stop)
void ServiceWait()
{
    QuestOrderRun run;
    run.order.word = QuestOrderWord::Way;
    run.order.end = QuestOrderEnd::Time;
    run.order.stop = QuestStopKind::Service;
    run.order.minutes = 2.0f;
    run.startedAt = 1;
    run.arrivedAt = 1000;
    std::uint32_t const stay = X::MinutesMs(2.0f);
    Check(!X::End(run, 1000 + X::LOOK_MS + 1, false).has_value() && !X::End(run, 1000 + stay - 1, false).has_value() &&
              X::End(run, 1000 + stay, false) == QuestOrderEnd::Time,
          "service wait: a waiting member stays its minutes at the stop and ends by time, never dry");
    run.order.stop = QuestStopKind::Quest;
    Check(X::End(run, 1000 + X::LOOK_MS + 1, false) == QuestOrderEnd::Dry,
          "service wait: the same way at a quest stop ends dry after the look time (the mutant's control)");
}

// The order's own waits (NoteWait) are no find, and the quiet, the emptiness and the working order read them as one
void OwnWaits()
{
    for (OrderWaitKind const kind : {OrderWaitKind::Group, OrderWaitKind::StandBack})
    {
        std::string const name = kind == OrderWaitKind::Group ? "wait for the group: " : "wait back: ";
        QuestOrderRun run;
        run.order.word = QuestOrderWord::Field;
        run.order.node = 5;
        run.order.minutes = 10.0f;
        run.startedAt = run.arrivedAt = run.pointAt = 1000;
        X::ReportEmpty(run, 2000);
        run.respawnMs = 43000;
        X::BeginPaidWait(run, 3000, 0.1f);
        bool const paid = X::PaidWait(run) && run.wait.kind == OrderWaitKind::Respawn && run.wait.since == 3000;
        X::NoteWait(run, kind, 2000);
        bool const tie = X::PaidWait(run);
        X::NoteWait(run, kind, 30000);
        Check(paid && tie && !X::PaidWait(run) && !X::EmptyHolds(run) && !X::AwaitsRespawn(run),
              name + "ends the emptiness and its paid wait (mutant: only a find does), not one reported at that time");
        X::NoteWait(run, kind, 40000);
        Check(X::QuietMs(run, 41000) == 1000 && !X::End(run, 40000 + X::LOOK_MS - 1, false).has_value() &&
                  X::End(run, 40000 + X::LOOK_MS, false) == QuestOrderEnd::Dry,
              name + "the quiet starts anew at its last tick (mutant: the quiet runs through it)");
        Check(X::Working(run, 40000 + X::LOOK_MS - 1, false) && !X::Working(run, 40000 + X::LOOK_MS, false),
              name + "the order works for the look time after it");
        bool const kept = run.wait.since == 2000 && run.lastFound == 0;
        run.lastFound = 42000;
        X::NoteWait(run, kind, 43000);
        Check(kept && run.wait.since == 43000 && run.wait.at == 43000 && run.lastFound == 42000,
              name + "it lasts while renewed, a find ends it, and it is no find");
        run.lastFound = 0;
        run.arrivedAt = 50000;
        run.pointAt = 0;
        Check(X::QuietMs(run, 60000) == 0, name + "one before the arrival starts no quiet at a node's place");
    }
}

// planner-3 PV6 (PV.2): a wait for a known respawn lasts until it, over a shorter price and over the order's stay
void RespawnWait()
{
    QuestOrderRun run;
    run.order.word = QuestOrderWord::Field;
    run.order.node = 5;
    run.order.minutes = 0.5f;
    run.startedAt = 1000;
    run.arrivedAt = 1000;
    run.pointAt = 1000;
    X::ReportEmpty(run, 2000);
    run.respawnMs = 43000;
    Check(X::BeginPaidWait(run, 3000, 0.1f) && run.wait.paidMs == 43000,
          "respawn wait: lasts to the respawn though the plan priced less (mutant: the price alone)");
    Check(!X::End(run, 45000, false).has_value(),
          "respawn wait: outlasts the order's stay until the respawn (mutant: the stay ends it dry)");
    Check(X::End(run, 46000, false) == QuestOrderEnd::Dry, "respawn wait: ends dry after the respawn without a find");
    X::ReportEmpty(run, 50000);
    Check(!run.respawnMs && !X::BeginPaidWait(run, 51000, 0.0f),
          "respawn wait: a new emptiness forgets it, and without one an unpriced stay begins no wait");
    run.respawnMs = 10000;
    Check(X::BeginPaidWait(run, 52000, 0.0f), "respawn wait: an unpriced stay waits for a known respawn");
    // planner-3 PV7: the camp trigger's cause spawn asks only while the bot awaits a known respawn
    Check(X::AwaitsRespawn(run), "respawn wait: a reported node with a known respawn awaits it");
    run.lastFound = 53000;
    Check(!X::AwaitsRespawn(run), "respawn wait: a find ends the awaiting (mutant: respawnMs alone)");
    X::ReportEmpty(run, 54000);
    Check(!X::AwaitsRespawn(run), "respawn wait: a new emptiness awaits nothing until its respawn is read");
}

// Questing-4 QU55: under the test constraint quickorder (run.quick) a field order's stay, its paid wait and its look
// time are a QUICK_DIVISOR-th as long; a plain order's and a quick hand-in order's are not
void QuickOrder()
{
    QuestOrderRun run;
    run.order.word = QuestOrderWord::Field;
    run.order.end = QuestOrderEnd::Done;
    run.order.minutes = 5.0f;
    run.startedAt = 1;
    run.arrivedAt = 1000;
    std::uint32_t const stay = X::MinutesMs(5.0f);
    std::uint32_t const quick = stay / X::QUICK_DIVISOR;
    Check(!X::End(run, 1000 + quick, true).has_value() && X::End(run, 1000 + stay, true) == QuestOrderEnd::Time,
          "quick: a plain field order's stay is its minutes");
    Check(!X::End(run, 1000 + X::LOOK_MS / X::QUICK_DIVISOR, false).has_value(), "quick: a plain look time is LOOK_MS");
    run.quick = true;
    Check(!X::End(run, 1000 + quick - 1, true).has_value() && X::End(run, 1000 + quick, true) == QuestOrderEnd::Time,
          "quick: a quick field order's stay is a quarter");
    Check(X::End(run, 1000 + X::LOOK_MS / X::QUICK_DIVISOR, false) == QuestOrderEnd::Dry,
          "quick: a quick field order's look time is a quarter");
    run.emptyAt = 2000;
    Check(X::BeginPaidWait(run, 3000, 4.0f) && run.wait.paidMs == X::MinutesMs(4.0f) / X::QUICK_DIVISOR,
          "quick: a quick field order's paid wait is a quarter of its price");
    QuestOrderRun npc = run;
    npc.order.word = QuestOrderWord::HandIn;
    Check(X::QuickMs(npc, stay) == stay && X::QuickMs(run, stay) == quick,
          "quick: only a field order is quickened, an order at NPCs keeps its stay");
}

// Questing-4 QU55: a quest that turned ready between two orders (no order counted it) gets its QuestReady row where an
// order that expects its hand-in starts: the hand-ins expected of quests ready and not yet counted, each once
void ReadyAtStart()
{
    QuestOrder order;
    order.word = QuestOrderWord::HandIn;
    order.expected = {
        {13, ORDER_HAND_IN, 0}, {10, ORDER_HAND_IN, 0}, {11, ORDER_HAND_IN, 0}, {12, 0, 1}, {10, ORDER_HAND_IN, 0}};
    auto const ready = [](std::uint32_t quest) { return quest == 10 || quest == 12 || quest == 13; };
    auto const counted = [](std::uint32_t quest) { return quest == 13; };
    std::vector<std::uint32_t> const named = X::ReadyUnnamed(order, ready, counted);
    Check(named == std::vector<std::uint32_t>{10},
          "ready-at-start: a ready hand-in no count named, once; not a counted one, an unready one or an objective");
    Check(X::ReadyUnnamed(order, ready, [](std::uint32_t) { return true; }).empty(),
          "ready-at-start: nothing when every ready quest was counted");
}

// WQ19b, handin-two and turnin-object: two ready quests with one creature ender at the place and one whose ender (an
// object) stands there too are expected, one ready quest with its ender elsewhere is not. Every ender takes them: done
// with three hand-ins; none does: no_ender after the look time with a failure row for each of the three; one does:
// no_ender later, a row for the other two only; other work found all the while: the stay's time, no failure row
void HandIns()
{
    float const x = -369.7f;
    float const y = -3005.3f;
    std::vector<FieldSpawn> const spawns = Numbered(
        {MakeSpawn(FieldKind::Creature, 3391, MAP_A, x + 6.0f, y - 4.0f),
         MakeSpawn(FieldKind::Object, 181643, MAP_A, x, y), MakeSpawn(FieldKind::Creature, 3390, MAP_A, x + 900.0f, y),
         MakeSpawn(FieldKind::Creature, 3255, MAP_A, x + 20.0f, y + 15.0f)});
    Members members;
    Hold(members, NODE_A, spawns, {0, 1, 3});
    Hold(members, NODE_B, spawns, {2});
    NodeTargets const targets = Plant(spawns, members);
    X::NodeView const view = X::ViewOf(&targets);
    std::vector<Need> const needs = {MakeNeed(55, 0, NeedKind::Kill, {{FieldKind::Creature, 3255, 1.0f}}, 4),
                                     MakeNeed(871, HAND_IN, NeedKind::HandIn, {{FieldKind::Creature, 3391, 1.0f}}, 1),
                                     MakeNeed(872, HAND_IN, NeedKind::HandIn, {{FieldKind::Creature, 3391, 1.0f}}, 1),
                                     MakeNeed(9476, HAND_IN, NeedKind::HandIn, {{FieldKind::Object, 181643, 1.0f}}, 1),
                                     MakeNeed(880, HAND_IN, NeedKind::HandIn, {{FieldKind::Creature, 3390, 1.0f}}, 1)};
    QuestOrder const order = X::FieldOrder(view, needs, MAP_A, NODE_A, x, y, 0.0f, 15.0f);
    std::vector<std::uint32_t> handIns;
    for (QuestOrderNeed const& expected : order.expected)
        if (expected.objective == HAND_IN)
            handIns.push_back(expected.quest);
    Check(order.expected.size() == 4 && handIns == std::vector<std::uint32_t>{871, 872, 9476} &&
              order.expected[0].objective == HAND_IN && order.expected[0].credits == 1,
          "handin-two: the three hand-ins at the place expected first (an object ender too), one credit each, not "
          "the one whose ender stands elsewhere; the kill too");
    X::PickAsk const ask{x, y};
    auto const fresh = [&order, &needs]()
    {
        QuestOrderRun run;
        run.order = order;
        run.open = X::Open(needs);
        run.open[0].left = 0;  // the kill is done: only the hand-ins are left
        return run;
    };

    QuestOrderRun all = fresh();
    auto const [allEnd, allSeconds] = TickAtPlace(all, {}, view, ask, 600, {{871, 6}, {872, 6}, {9476, 8}});
    Check(allEnd == QuestOrderEnd::Done && allSeconds == 8 && all.handIns == 3,
          "handin-two: done once the three are handed in (" + Name(allEnd) + " at " + std::to_string(allSeconds) +
              " s, " + std::to_string(all.handIns) + " hand-ins)");
    Check(X::NoteHandIns(all, 99000, [](std::uint32_t) { return true; }) == 1 && all.handIns == 4,
          "a ready quest handed in whose ender was not expected counts too, once");
    Check(X::NoteHandIns(all, 99000, [](std::uint32_t) { return true; }) == 0 && all.handIns == 4,
          "a quest handed in is counted once");

    QuestOrderRun none = fresh();
    auto const [noneEnd, noneSeconds] = TickAtPlace(none, {}, view, ask, 600);
    std::vector<std::uint32_t> const noneRows = X::NoEnderQuests(none);
    Check(noneEnd == QuestOrderEnd::NoEnder && noneSeconds == X::LOOK_MS / 1000 &&
              noneRows == std::vector<std::uint32_t>{871, 872, 9476},
          "no ender takes them: no_ender after the look time, a failure row for each of the three (" + Name(noneEnd) +
              " at " + std::to_string(noneSeconds) + " s, " + std::to_string(noneRows.size()) + " rows)");
    Check(X::OutcomeOf(QuestOrderEnd::NoEnder) == StatusEnd::Outcome::Abandoned &&
              std::string(X::RowSource(QuestOrderWord::Field, QuestOrderEnd::NoEnder)) == "field:no_ender" &&
              std::string(QuestOrderEndName(QuestOrderEnd::NoEnder)) == "no_ender",
          "no_ender: Abandoned (the failure row at the door), the row field:no_ender");

    QuestOrderRun one = fresh();
    auto const [oneEnd, oneSeconds] = TickAtPlace(one, {}, view, ask, 600, {{872, 10}});
    std::vector<std::uint32_t> const oneRows = X::NoEnderQuests(one);
    Check(oneEnd == QuestOrderEnd::NoEnder && oneSeconds == 10 + X::LOOK_MS / 1000 &&
              oneRows == std::vector<std::uint32_t>{871, 9476} && one.handIns == 1,
          "one ender takes its quest: the look time starts again, no_ender then, no row for the quest handed in (" +
              Name(oneEnd) + " at " + std::to_string(oneSeconds) + " s)");

    QuestOrderRun busy = fresh();
    busy.order.minutes = 2.0f;
    busy.open[0].left = 4;  // the kill goes on all the while, no credit
    std::vector<X::Candidate> const boars = {
        {0, FieldKind::Creature, 0, MAP_A, x + 20.0f, y + 15.0f, TargetJudgement::Unasked, spawns[3].guid}};
    auto const [busyEnd, busySeconds] = TickAtPlace(busy, boars, view, ask, 600);
    Check(busyEnd == QuestOrderEnd::Time && busySeconds == 120 &&
              X::OutcomeOf(QuestOrderEnd::Time) != StatusEnd::Outcome::Abandoned,
          "work found all the while: the stay's time, no failure row (" + Name(busyEnd) + ")");
}

// WQ20: what a walk to the place did
struct Walked
{
    std::optional<QuestOrderEnd> end;
    int ticks{0};
    int picks{0};
    std::map<std::uint32_t, std::uint32_t> progress;  // per quest
};

// Walks an order from a start to its place, `step` yards a tick, the candidates seen every tick; a pick is worked
// `fightTicks` ticks (the bot stands), then credits its need once and is gone; the arrival within 10 yards of the place
Walked WalkOrder(QuestOrderRun& run, float x, float y, std::vector<X::Candidate> candidates, float step, int fightTicks)
{
    constexpr float ARRIVE_YARDS = 10.0f;  // the executor's QUEST_ARRIVE_YARDS
    std::uint32_t const base = 7001;
    run.startedAt = base;
    run.lastCount = base;
    for (QuestOrderOpen const& need : run.open)
        X::Note(run.marks, need.quest, 0);
    Walked walked;
    std::optional<std::size_t> held;
    int fighting = 0;
    for (int tick = 0; tick < 2000 && !walked.end; ++tick)
    {
        std::uint32_t const now = base + static_cast<std::uint32_t>(tick) * TICK_MS;
        float const left = std::hypot(run.order.x - x, run.order.y - y);
        if (!run.arrivedAt && left <= ARRIVE_YARDS)
            run.arrivedAt = X::Stamp(now);
        X::NoteCloser(run, left, now);
        bool finding = fighting > 0;
        if (fighting && !--fighting)
        {
            QuestOrderOpen& need = run.open[candidates[*held].need];
            if (need.left)
            {
                --need.left;
                std::uint32_t const added = X::Note(run.marks, need.quest, ++walked.progress[need.quest]);
                (run.arrivedAt ? run.placeCredits : run.wayCredits) += added;
                X::NoteCounted(run, now);
            }
            candidates.erase(candidates.begin() + static_cast<std::ptrdiff_t>(*held));
            held.reset();
        }
        else if (!fighting)
        {
            X::PickAsk const ask{x, y, !run.arrivedAt};
            held = X::Pick(candidates, run.open, run.order, NO_NODES, ask);
            if (held)
            {
                ++walked.picks;
                fighting = fightTicks;
                finding = true;
                run.lastFound = now;
            }
            else if (!run.arrivedAt)
            {
                float const move = std::min(step, left);
                x += (run.order.x - x) / left * move;
                y += (run.order.y - y) / left * move;
            }
        }
        walked.end = X::End(run, now, finding);
        walked.ticks = tick;
    }
    return walked;
}

// WQ20, the three matrix cases' shapes. way-kill: quest 183's boars in Coldridge Valley, a way of 256 yards with the
// allowance 60; a boar 45 yards off the line near the start (beyond grind's 30 yards, out of the place's field) is
// taken on the way: one way credit, the end arrived. way-far: Garrick Padfoot (quest 6, the one spawn of its entry)
// 70 yards off a way of 238 yards with the allowance 20, out of the place's field: never taken, arrived with no credit;
// a nearer Garrick-like target off the way is not held while one on the way is there. way-trip: quest 845's zhevras on
// a way of 449 yards in the Barrens, mounted (22 yards a tick), a minute's fight per pick: two way credits and the
// arrival well within the bound
void WayCases()
{
    Check(X::Detour(0.0f, 0.0f, 50.0f, 0.0f, 100.0f, 0.0f, 1.0f) &&
              !X::Detour(0.0f, 0.0f, 50.0f, 0.0f, 100.0f, 0.0f, 0.0f) &&
              !X::Detour(0.0f, 0.0f, 50.0f, 0.0f, 100.0f, 0.0f, -5.0f),
          "Detour: on the line taken; an allowance of 0 or less takes nothing, not even on the line");
    Check(X::Detour(0.0f, 0.0f, -10.0f, 0.0f, 100.0f, 0.0f, 20.0f) &&
              !X::Detour(0.0f, 0.0f, -10.5f, 0.0f, 100.0f, 0.0f, 20.0f) &&
              X::Detour(0.0f, 0.0f, 50.0f, 30.0f, 100.0f, 0.0f, 20.0f) &&
              !X::Detour(0.0f, 0.0f, 50.0f, 40.0f, 100.0f, 0.0f, 20.0f),
          "Detour: 10 yards back costs 20 (taken at 20, 10.5 back not); 30 yards off the middle of 100 costs 16.6, 40 "
          "costs 28");

    // way-kill
    float const killX = -6257.0f;
    float const killY = 678.1f;
    QuestOrder const kill = X::WayOrder(MAP_A, killX, killY, 0.0f, 60.0f);
    Check(kill.word == QuestOrderWord::Way && kill.end == QuestOrderEnd::Arrived && kill.expected.empty() &&
              kill.allowanceYards == 60.0f && kill.cell == FieldCellKeyAt(MAP_A, killX, killY) &&
              kill.minutes == X::WAY_MINUTES,
          "way-kill: a way order, nothing expected, the end its arrival");
    std::vector<X::Candidate> const boars = {{0, FieldKind::Creature, 0, MAP_A, -6228.7f, 451.3f},
                                             {0, FieldKind::Creature, 0, MAP_A, -6290.0f, 380.0f}};
    Check(!X::AtPlace(kill, NO_NODES, FieldKind::Creature, 0, MAP_A, boars[0].x, boars[0].y) &&
              !X::AtPlace(kill, NO_NODES, FieldKind::Creature, 0, MAP_A, boars[1].x, boars[1].y),
          "way-kill: the boars lie beyond the place's reach (the allowance takes them, not the place)");
    QuestOrderRun killRun;
    killRun.order = kill;
    killRun.order.walkMinutes = 256.0f / 7.0f / 60.0f;
    killRun.open = {{183, 0, 12}};
    Walked const killed = WalkOrder(killRun, -6276.2f, 422.8f, boars, 14.0f, 10);
    Unpacked const killRow = Unpack(X::RowAmount(killRun.placeCredits, killRun.wayCredits, 1, killRun.order.cell));
    Check(killed.end == QuestOrderEnd::Arrived && killed.picks == 1 && killRun.wayCredits == 1 &&
              killRun.placeCredits == 0 && X::QuestsCredited(killRun.marks) == 1 && killRow.wayCredits == 1 &&
              std::string(X::RowSource(kill.word, *killed.end)) == "way:arrived",
          "way-kill: the boar 45 yards off the line taken on the way, the one behind left; arrived with one way credit "
          "(" +
              Name(killed.end) + ", " + std::to_string(killed.picks) + " picks, " + std::to_string(killRun.wayCredits) +
              " way credits)");
    QuestOrderRun narrow;
    narrow.order = kill;
    narrow.order.allowanceYards = 20.0f;
    narrow.order.walkMinutes = killRun.order.walkMinutes;
    narrow.open = {{183, 0, 12}};
    Walked const left = WalkOrder(narrow, -6276.2f, 422.8f, boars, 14.0f, 10);
    Check(left.end == QuestOrderEnd::Arrived && left.picks == 0 && narrow.wayCredits == 0,
          "way-kill with the allowance 20: the boar 45 yards off the line is left");
    std::vector<X::Candidate> line;
    for (int i = 0; i < 12; ++i)
    {
        float const t = 0.04f + 0.06f * static_cast<float>(i);
        line.push_back(
            {0, FieldKind::Creature, 0, MAP_A, -6276.2f + (killX + 6276.2f) * t, 422.8f + (killY - 422.8f) * t});
    }
    QuestOrderRun busy;
    busy.order = kill;
    busy.order.walkMinutes = killRun.order.walkMinutes;
    busy.open = {{183, 0, 12}};
    Walked const cleared = WalkOrder(busy, -6276.2f, 422.8f, line, 14.0f, 30);
    float const walkBoundTicks = (X::WALK_SLACK * busy.order.walkMinutes + X::WAY_MINUTES) * 60.0f / 2.0f;
    Check(cleared.end == QuestOrderEnd::Arrived && cleared.picks == 12 && busy.wayCredits == 12 &&
              static_cast<float>(cleared.ticks) > walkBoundTicks,
          "way-kill busy: twelve boars on the line, a minute each, all taken on the way and then the arrival, past "
          "twice the walk plus the stay: each credit restarts the walk's clock (" +
              Name(cleared.end) + " at tick " + std::to_string(cleared.ticks) + ", " + std::to_string(cleared.picks) +
              " picks)");

    // way-far
    float const farX = -8886.7f;
    float const farY = -392.4f;
    QuestOrderRun farRun;
    farRun.order = X::WayOrder(MAP_A, farX, farY, 0.0f, 20.0f);
    farRun.order.walkMinutes = 238.0f / 7.0f / 60.0f;
    farRun.open = {{6, 0, 1}};
    X::Candidate const garrick{0, FieldKind::Creature, 0, MAP_A, -9056.5f, -460.9f};
    Check(!X::AtPlace(farRun.order, NO_NODES, FieldKind::Creature, 0, MAP_A, garrick.x, garrick.y),
          "way-far: Garrick beyond the place's reach");
    Walked const far = WalkOrder(farRun, -9124.9f, -389.3f, {garrick}, 14.0f, 10);
    Check(far.end == QuestOrderEnd::Arrived && far.picks == 0 && farRun.wayCredits == 0 &&
              X::QuestsCredited(farRun.marks) == 0 &&
              std::string(X::RowSource(farRun.order.word, *far.end)) == "way:arrived",
          "way-far: Garrick 70 yards off the line never taken; arrived with no credit (" + Name(far.end) + ", " +
              std::to_string(far.picks) + " picks)");
    X::PickAsk const abreast{-9056.5f, -390.3f, true};
    X::Candidate const ahead{0, FieldKind::Creature, 0, MAP_A, -8966.5f, -391.0f};
    std::vector<X::Candidate> const both = {garrick, ahead};
    std::optional<std::size_t> const held = X::Pick(both, farRun.open, farRun.order, NO_NODES, abreast);
    Check(!X::OnOrder(farRun.order, NO_NODES, abreast, FieldKind::Creature, 0, MAP_A, garrick.x, garrick.y) &&
              X::OnOrder(farRun.order, NO_NODES, abreast, FieldKind::Creature, 0, MAP_A, ahead.x, ahead.y) &&
              held == std::size_t{1},
          "way-far: abreast of Garrick (70 yards) a target 90 yards ahead on the line is held, not the nearer one off "
          "the way");
    X::PickAsk arrivedAsk = abreast;
    arrivedAsk.onWay = false;
    Check(X::OnOrder(farRun.order, NO_NODES, abreast, FieldKind::Creature, 0, MAP_A, -9010.0f, -391.0f) &&
              !X::AtPlace(farRun.order, NO_NODES, FieldKind::Creature, 0, MAP_A, -9010.0f, -391.0f) &&
              !X::OnOrder(farRun.order, NO_NODES, arrivedAsk, FieldKind::Creature, 0, MAP_A, -9010.0f, -391.0f) &&
              !X::OnOrder(farRun.order, NO_NODES, abreast, FieldKind::Creature, 0, MAP_B, -9010.0f, -391.0f),
          "OnOrder: a point on the line beyond the place's reach is on the way; after the arrival the allowance is "
          "gone; another map is never on the way");

    // way-trip
    QuestOrderRun trip;
    trip.order = X::WayOrder(MAP_B, 291.3f, -2745.6f, 0.0f, 60.0f);
    trip.order.walkMinutes = 449.0f / 7.0f / 60.0f;  // the plan walks at running speed
    trip.open = {{845, 0, 4}};
    std::vector<X::Candidate> const zhevras = {{0, FieldKind::Creature, 0, MAP_B, 144.4f, -3019.3f},
                                               {0, FieldKind::Creature, 0, MAP_B, 148.7f, -2931.0f},
                                               {0, FieldKind::Creature, 0, MAP_B, 49.9f, -3260.0f}};
    Walked const tripped = WalkOrder(trip, 49.9f, -3124.1f, zhevras, 22.4f, 30);
    float const boundTicks = (X::WALK_SLACK * trip.order.walkMinutes + X::WAY_MINUTES) * 60.0f / 2.0f;
    Check(tripped.end == QuestOrderEnd::Arrived && tripped.picks == 2 && trip.wayCredits == 2 &&
              static_cast<float>(tripped.ticks) < boundTicks,
          "way-trip: two zhevras on the way taken, the one behind left; arrived within the bound after two minutes' "
          "fights (" +
              Name(tripped.end) + " at tick " + std::to_string(tripped.ticks) + ", " + std::to_string(tripped.picks) +
              " picks)");
}

// The bounds: an order that never arrives ends at twice its walk plus its stay; a replaced order ends replaced first;
// a way ends on its arrival; the stamps wrap
void Bounds()
{
    QuestOrderRun run;
    run.order.minutes = 3.0f;
    run.order.walkMinutes = 2.0f;
    run.order.expected.push_back({7, 0, 2});
    run.open.push_back({7, 0, 2});
    run.startedAt = 0xFFFFFFFFu - 30000;  // wraps during the walk
    std::uint32_t const deadline = run.startedAt + 7 * MS_PER_MINUTE;
    Check(!X::End(run, deadline - 1, false).has_value(), "walk bound: no end a millisecond before 2 x walk + stay");
    Check(X::End(run, deadline, false) == QuestOrderEnd::Time, "walk bound: time at 2 x walk + stay, across a wrap");
    run.lastCount = run.startedAt + 4 * MS_PER_MINUTE;  // a credit on the way, after the wrap
    Check(!X::End(run, deadline, false).has_value() &&
              !X::End(run, run.lastCount + 7 * MS_PER_MINUTE - 1, false).has_value() &&
              X::End(run, run.lastCount + 7 * MS_PER_MINUTE, false) == QuestOrderEnd::Time,
          "walk bound: a count on the way (a credit) restarts it");
    run.lastCount = 0;
    run.lastFound = run.startedAt + 4 * MS_PER_MINUTE;  // a candidate seen, no credit: sightings never end
    Check(X::End(run, deadline, false) == QuestOrderEnd::Time,
          "walk bound: a sighting without a credit does not restart it");
    run.lastFound = 0;
    run.arrivedAt = run.startedAt + MS_PER_MINUTE;
    Check(!X::End(run, run.arrivedAt + 3 * MS_PER_MINUTE - 1, true).has_value() &&
              X::End(run, run.arrivedAt + 3 * MS_PER_MINUTE, true) == QuestOrderEnd::Time,
          "stay: time when the stay has passed since the arrival");
    run.open[0].left = 0;
    run.replaced = true;
    Check(X::End(run, run.arrivedAt + 1, true) == QuestOrderEnd::Replaced, "replaced comes before done");
    run.replaced = false;
    Check(X::End(run, run.arrivedAt + 1, true) == QuestOrderEnd::Done, "done once the expected need is closed");
    QuestOrderRun way;
    way.order.word = QuestOrderWord::Way;
    way.order.end = QuestOrderEnd::Arrived;
    way.order.minutes = 5.0f;
    way.startedAt = 100;
    Check(!X::End(way, 200, false).has_value(), "way: no end on the way");
    way.arrivedAt = 300;
    Check(X::End(way, 300, false) == QuestOrderEnd::Arrived, "way: arrived at the place");
    Check(!X::End(way, 300, true).has_value() && X::End(way, 301, false) == QuestOrderEnd::Arrived &&
              X::End(way, 300 + 5 * MS_PER_MINUTE, true) == QuestOrderEnd::Time,
          "way: arrived holding a target, it ends once the target is let go; the stay bounds the hold");
    Check(X::Stamp(0) == 1 && X::Stamp(5) == 5, "a stamp is never 0 (not yet)");
    Unpacked const u = Unpack(X::RowAmount(5000, 3, 12, FieldCellKey(MAP_A, -112, 8)));
    Check(u.placeCredits == X::ROW_COUNT_MAX && u.wayCredits == 3 && u.minutes == 12 && u.cellX == -112 && u.cellY == 8,
          "row: credits capped, a negative cell kept");
    Check(X::RowAmount(4095, 4095, 4095, FieldCellKey(MAP_A, -512, -512)) > 0, "row: the amount is never negative");
    // Questing-3 QT13: the plans' bits above the cell leave every field below as it was
    std::int64_t const plain = X::RowAmount(5000, 3, 12, FieldCellKey(MAP_A, -112, 8));
    std::int64_t const kept =
        X::RowAmount(5000, 3, 12, FieldCellKey(MAP_A, -112, 8), ORDER_KEPT_WORKING | ORDER_ROUTE_REPLACED);
    std::int64_t const all = X::RowAmount(4095, 4095, 4095, FieldCellKey(MAP_A, -512, -512), 0xFF);
    Check((kept >> 56) == 6 && (kept & ((std::int64_t{1} << 56) - 1)) == plain && (all >> 56) == 7 && all > 0,
          "row: the plans' bits at 56 (kept first 1, kept working 2, replaced by the route 4), the fields below "
          "unchanged, never negative (mutant: the bits over the cell)");

    // Consolidation-4 CN25b: the reason at bits 59-62, and the endings the row tells apart
    std::int64_t const why = X::RowAmount(5000, 3, 12, FieldCellKey(MAP_A, -112, 8), 0, QuestOrderWhy::WalkFailed);
    Check(Unpack(why).why == 11 && (why & ((std::int64_t{1} << 59) - 1)) == plain && why > 0 && Unpack(all).why == 0,
          "row: the reason at 59, the fields below unchanged, never negative");
    auto const is = [](X::RowEnding row, char const* source, QuestOrderWhy reason)
    { return std::string(row.source) == source && row.why == reason; };
    QuestOrderEnd const replaced = QuestOrderEnd::Replaced;
    QuestOrderWord const field = QuestOrderWord::Field;
    Check(is(X::RowEndingOf(field, replaced, true, QuestOrderWhy::QuestGone, true), "field:replaced",
             QuestOrderWhy::QuestGone) &&
              is(X::RowEndingOf(field, replaced, true, QuestOrderWhy::Visit, false), "field:stop_over",
                 QuestOrderWhy::Visit) &&
              is(X::RowEndingOf(QuestOrderWord::HandIn, replaced, true, QuestOrderWhy::StopMoved, true),
                 "hand_in:stop_over", QuestOrderWhy::StopMoved) &&
              is(X::RowEndingOf(QuestOrderWord::Way, replaced, false, QuestOrderWhy::StopMoved, true), "way:taken",
                 QuestOrderWhy::Switch) &&
              is(X::RowEndingOf(field, replaced, false, QuestOrderWhy::None, false), "field:taken",
                 QuestOrderWhy::WalkFailed) &&
              is(X::RowEndingOf(field, QuestOrderEnd::Done, true, QuestOrderWhy::Died, false), "field:done",
                 QuestOrderWhy::None),
          "row (CN25b): a newer plan, the group's stop over and a taken order each with their word and reason; an own "
          "end keeps its word and has no reason");
}
}  // namespace

// Groups-guilds WS13b: a help order (another member's needs at the group's stop) is counted open, so it does not end
// done at its first tick; it ends by its quiet or its stay. Its needs are no quest of the log: no recount, no ready
// quest, and a newer share of the stop closes the help needs it no longer expects
void HelpOrders()
{
    constexpr std::uint32_t QUEST_H = 7;
    constexpr std::uint32_t QUEST_OWN = 8;
    QuestOrder order;
    order.word = QuestOrderWord::Field;
    order.end = QuestOrderEnd::Done;
    order.mapId = MAP_A;
    order.x = -8779.0f;
    order.y = -173.0f;
    order.cell = FieldCellKeyAt(MAP_A, order.x, order.y);
    order.expected = {{QUEST_H, 0, 0, 0b10}};
    order.walkMinutes = 1.0f;
    order.minutes = 5.0f;
    QuestOrder mixed = order;
    mixed.expected.push_back({QUEST_OWN, 0, 2, 0});
    QuestOrder handIn = order;
    handIn.expected = {{QUEST_H, HAND_IN, 0, 0b10}};
    Check(X::HelpOnly(order) && !X::HelpOnly(mixed) && !X::HelpOnly(handIn) && !X::HelpOnly(QuestOrder{}),
          "help: an order of another member's needs alone is help only; one with an own credit, a hand-in or no need "
          "is not (mutant: members ignored)");
    auto const helps = [](std::uint32_t, std::uint32_t) { return true; };
    {
        QuestOrderRun run;
        run.order = order;
        run.startedAt = run.lastCount = X::Stamp(1000);
        X::OpenHelps(run.open, run.order, helps);
        X::OpenHelps(run.open, run.order, helps);
        bool const opened = run.open.size() == 1 && run.open[0].help && run.open[0].left == 1 &&
                            X::ExpectedOpen(order, run.open) && !X::End(run, 1000, false);
        run.arrivedAt = X::Stamp(2000);
        Check(opened && !X::End(run, 2000 + X::LOOK_MS - 1, false) &&
                  X::End(run, 2000 + X::LOOK_MS, false) == QuestOrderEnd::Dry,
              "help: a help need is open once (left 1), so the order is not done at its first tick and ends dry by "
              "its quiet at the place (mutant: OpenHelps opens nothing, the order ends done at once)");
        auto const always = [](std::uint32_t) { return true; };
        Check(!X::CountAgain(run.open, always, always) && X::TurnedReady(run.open, always).empty(),
              "help: a help need's quest is in no log: the tick does not count again for it and names no ready "
              "quest (mutant: help needs counted as worked)");
        Check(X::HelpOpen(run.open, QUEST_H, 0) && !X::HelpOpen(run.open, QUEST_H, 1) &&
                  !X::HelpOpen(run.open, QUEST_OWN, 0),
              "help: the held pick of a help need stays open by the order's count (mutant: PickOpen asks the log)");
        run.order = mixed;
        run.order.expected.erase(run.order.expected.begin());
        X::KeepHelps(run.open, run.order);
        bool const closed = run.open[0].left == 0 && !X::HelpOpen(run.open, QUEST_H, 0);
        run.order = order;
        X::KeepHelps(run.open, run.order);
        Check(closed && run.open[0].left == 1 && run.open.size() == 1,
              "help: a newer share of the stop that no longer expects the help need closes it in place, and opens it "
              "again when it is expected again (mutant: KeepHelps keeps every help need)");
    }
    {
        std::vector<QuestOrderOpen> logged = {{QUEST_H, 0, 3}};
        X::OpenHelps(logged, order, helps);
        std::vector<QuestOrderOpen> none;
        X::OpenHelps(none, order, [](std::uint32_t, std::uint32_t) { return false; });
        std::vector<QuestOrderOpen> mine;
        X::OpenHelps(mine, mixed, helps);
        Check(logged.size() == 1 && !logged[0].help && none.empty() && mine.size() == 1 && mine[0].quest == QUEST_H,
              "help: no help need where the log holds the objective open itself, none the bot cannot help with, and "
              "an own need is never a help need (mutant: help needs added beside the log's)");
    }
}

// WQ18b: an order of takes only (the pickup at a hub), the end that names the bags, the order's own end at the
// status door
void SwitchRules()
{
    constexpr std::uint32_t QUEST_A = 50;
    constexpr std::uint32_t QUEST_B = 51;
    QuestOrder order;
    order.word = QuestOrderWord::HandIn;
    order.end = QuestOrderEnd::Done;
    order.mapId = MAP_A;
    order.x = -8903.0f;
    order.y = -163.0f;
    order.cell = FieldCellKeyAt(MAP_A, order.x, order.y);
    order.expected = {{QUEST_A, TAKE, 1}, {QUEST_B, TAKE, 1}};
    order.walkMinutes = 1.0f;
    order.minutes = 5.0f;
    std::set<std::uint32_t> taken;
    auto const takeable = [&taken](std::uint32_t quest) { return taken.count(quest) == 0; };
    // The order's count of a log that holds none of its quests
    auto const counted = [&takeable](QuestOrderRun& run)
    {
        run.open.clear();
        X::OpenTakes(run.open, run.order, takeable);
    };
    {
        QuestOrderRun run;
        run.order = order;
        run.startedAt = run.lastCount = X::Stamp(1000);
        counted(run);
        bool const opened = run.open.size() == 2 && X::ExpectedOpen(order, run.open) && !X::End(run, 1000, false);
        X::OpenTakes(run.open, run.order, takeable);
        bool const once = run.open.size() == 2;
        taken.insert(QUEST_A);
        counted(run);
        bool const half = run.open.size() == 1 && !X::End(run, 3000, false);
        taken.insert(QUEST_B);
        counted(run);
        Check(opened && once && half && X::End(run, 5000, false) == QuestOrderEnd::Done,
              "take-only: an order that expects only takes is not done at its first tick; it is done once the last "
              "quest is taken (mutant: OpenTakes opens nothing)");
    }
    {
        taken.clear();
        QuestOrderRun dry;
        dry.order = order;
        dry.startedAt = dry.lastCount = X::Stamp(1000);
        dry.arrivedAt = X::Stamp(2000);
        counted(dry);
        Check(!X::End(dry, 2000 + X::LOOK_MS - 1, false) && X::End(dry, 2000 + X::LOOK_MS, false) == QuestOrderEnd::Dry,
              "take-only: a take that never comes ends dry after the look time at the place (its give-up: "
              "RefusedTakes)");
    }
    {
        std::vector<QuestOrderOpen> const counts = {{7, 0, 2}, {8, HAND_IN, 1}, {9, 1, 0}};
        taken = {QUEST_B};
        bool const byNeed =
            X::NeedOpen(counts, {QUEST_A, TAKE, 1}, takeable) && !X::NeedOpen(counts, {QUEST_B, TAKE, 1}, takeable) &&
            X::NeedOpen(counts, {7, 0, 2}, takeable) && X::NeedOpen(counts, {8, HAND_IN, 1}, takeable) &&
            !X::NeedOpen(counts, {9, 1, 1}, takeable) && !X::NeedOpen(counts, {7, 1, 1}, takeable);
        taken = {QUEST_A, QUEST_B};
        QuestOrderRun gone;
        gone.order = order;
        counted(gone);
        Check(byNeed && gone.open.empty() && !X::NeedOpen(counts, order.expected.front(), takeable),
              "need open: a take while its quest can be taken, any other need while the log has credits left; an "
              "order whose takes are all gone has nothing open, so the route does not start it");
    }

    auto const handIns = []
    {
        QuestOrderRun at;
        at.order.word = QuestOrderWord::HandIn;
        at.order.expected = {{60, HAND_IN, 1}, {61, HAND_IN, 1}, {62, HAND_IN, 1}};
        at.open = {{60, HAND_IN, 1}, {61, HAND_IN, 1}, {62, HAND_IN, 1}, {70, 0, 4}};
        return at;
    };
    {
        QuestOrderRun all = handIns();
        QuestOrderEnd const end = X::NameEnd(all, QuestOrderEnd::NoEnder, [](std::uint32_t) { return true; });
        Check(end == QuestOrderEnd::Bags && X::NoEnderQuests(all).empty() && all.open.back().left == 4 &&
                  X::OutcomeOf(end) == StatusEnd::Outcome::TimedOut &&
                  !Pursuit::WritesFailure(X::OutcomeOf(end), QuestOrderEndName(end)) &&
                  std::string(QuestOrderEndName(end)) == "bags" &&
                  std::string(X::RowSource(QuestOrderWord::Field, end)) == "field:bags" &&
                  std::string(X::RowSource(QuestOrderWord::HandIn, end)) == "hand_in:bags" &&
                  std::string(X::RowSource(QuestOrderWord::Way, end)) == "way:bags",
              "bags: every expected hand-in left is one the bags refuse: the order ends bags, by the clock, with no "
              "failure row for any quest (mutant: NameEnd keeps no_ender)");
        QuestOrderRun mixed = handIns();
        QuestOrderEnd const mixedEnd =
            X::NameEnd(mixed, QuestOrderEnd::NoEnder, [](std::uint32_t quest) { return quest == 61; });
        Check(mixedEnd == QuestOrderEnd::NoEnder && X::NoEnderQuests(mixed) == std::vector<std::uint32_t>{60, 62} &&
                  Pursuit::WritesFailure(X::OutcomeOf(mixedEnd), QuestOrderEndName(mixedEnd)),
              "bags: with a hand-in its ender failed among them the end stays no_ender, and only that one's quests "
              "get a failure row");
        QuestOrderRun none = handIns();
        bool const kept =
            X::NameEnd(none, QuestOrderEnd::NoEnder, [](std::uint32_t) { return false; }) == QuestOrderEnd::NoEnder &&
            X::NoEnderQuests(none).size() == 3;
        std::size_t passedOn = 0;
        for (QuestOrderEnd const other : {QuestOrderEnd::Done, QuestOrderEnd::Arrived, QuestOrderEnd::Time,
                                          QuestOrderEnd::Dry, QuestOrderEnd::Replaced, QuestOrderEnd::Danger})
        {
            QuestOrderRun run = handIns();
            passedOn += X::NameEnd(run, other, [](std::uint32_t) { return true; }) == other &&
                        X::NoEnderQuests(run).size() == 3;
        }
        Check(kept && passedOn == 6, "bags: no refusal keeps no_ender with its rows; any other end is named as found");
        // PT5: a hand-in whose ender is away closes its need with no row; every quest away is ender_away, a mix leaves
        // the refused ones their no_ender (mutant: the away test not asked)
        auto const never = [](std::uint32_t) { return false; };
        QuestOrderRun allAway = handIns();
        QuestOrderEnd const awayEnd =
            X::NameEnd(allAway, QuestOrderEnd::NoEnder, never, never, [](std::uint32_t) { return true; });
        Check(awayEnd == QuestOrderEnd::EnderAway && X::NoEnderQuests(allAway).empty() &&
                  allAway.open.back().left == 4 && X::OutcomeOf(awayEnd) == StatusEnd::Outcome::TimedOut &&
                  !Pursuit::WritesFailure(X::OutcomeOf(awayEnd), QuestOrderEndName(awayEnd)) &&
                  !X::GivesUpTakes(awayEnd) && std::string(QuestOrderEndName(awayEnd)) == "ender_away" &&
                  std::string(X::RowSource(QuestOrderWord::HandIn, awayEnd)) == "hand_in:ender_away",
              "ender away: every hand-in left is one whose ender is away: the end is ender_away, no row, no give-up");
        QuestOrderRun mixedAway = handIns();
        QuestOrderEnd const mixedAwayEnd = X::NameEnd(mixedAway, QuestOrderEnd::NoEnder, never, never,
                                                      [](std::uint32_t quest) { return quest != 61; });
        Check(mixedAwayEnd == QuestOrderEnd::NoEnder && X::NoEnderQuests(mixedAway) == std::vector<std::uint32_t>{61},
              "ender away: with a refused ender among them the end stays no_ender, and only the refused one's quest "
              "gets a row");
        QuestOrderRun bagsAndAway = handIns();
        QuestOrderEnd const bagsAwayEnd = X::NameEnd(
            bagsAndAway, QuestOrderEnd::NoEnder, [](std::uint32_t quest) { return quest == 60; }, never,
            [](std::uint32_t quest) { return quest != 60; });
        Check(bagsAwayEnd == QuestOrderEnd::EnderAway && X::NoEnderQuests(bagsAndAway).empty(),
              "ender away: bags-refused and away hand-ins together end ender_away with no row");
        // PW9: a no_ender end names its cause beside the end (a word, not a new end: name, row source and outcome
        // stay); one case per cause. The look's facts go in, the word comes out (mutant: Classify returns one word)
        namespace QA = Planner::QuestAway;
        Planner::GoalApply::BotGoals book;
        bool const refused = QA::Judge(book, 60, 10, 1000, std::nullopt).verdict == QA::Verdict::NoEnder &&
                             QA::Classify(true, true, true, false) == QA::NoEnderCause::Refused &&
                             std::string(QA::NoEnderCauseName(QA::NoEnderCause::Refused)) == "refused";
        Check(refused,
              "no_ender cause refused: an ender stands near and takes no hand-in (Judge with no hold is "
              "NoEnder): `refused` (mutant: a standing ender counted as not near)");
        std::vector<QA::Verdict> seen;
        for (std::uint32_t at = 0; at < Planner::FailureBook::GIVE_UP_IN_ROW; ++at)
            seen.push_back(QA::Judge(book, 61, 10, 1000, std::optional<std::uint64_t>(5000)).verdict);
        Check(seen[0] == QA::Verdict::Away && seen[1] == QA::Verdict::Away && seen[2] == QA::Verdict::NoEnder &&
                  QA::Classify(true, true, false, true) == QA::NoEnderCause::ThirdAway &&
                  QA::Classify(true, true, true, true) == QA::NoEnderCause::Refused &&
                  std::string(QA::NoEnderCauseName(QA::NoEnderCause::ThirdAway)) == "third_away",
              "no_ender cause third_away: the first two away are Away, the third in a row is NoEnder with `third_away` "
              "(an ender standing at the third look is still `refused`; mutant: GIVE_UP_IN_ROW counted from one)");
        Check(QA::Classify(false, false, false, false) == QA::NoEnderCause::NotNear &&
                  std::string(QA::NoEnderCauseName(QA::NoEnderCause::NotNear)) == "not_near",
              "no_ender cause not_near: no usable ender within the order's reach: `not_near` (mutant: out_of_reach)");
        Check(QA::Classify(false, true, false, false) == QA::NoEnderCause::OutOfReach &&
                  std::string(QA::NoEnderCauseName(QA::NoEnderCause::OutOfReach)) == "out_of_reach",
              "no_ender cause out_of_reach: a usable ender within the order's reach but not the look's: "
              "`out_of_reach` (mutant: not_near)");
        QuestOrderRun causeOrder = handIns();
        QuestOrderEnd const causeEnd = X::NameEnd(causeOrder, QuestOrderEnd::NoEnder, never, never,
                                                  [](std::uint32_t quest) { return quest != 62; });
        Check(causeEnd == QuestOrderEnd::NoEnder && X::NoEnderQuests(causeOrder) == std::vector<std::uint32_t>{62} &&
                  std::string(QuestOrderEndName(causeEnd)) == "no_ender" &&
                  std::string(X::RowSource(QuestOrderWord::HandIn, causeEnd)) == "hand_in:no_ender" &&
                  X::OutcomeOf(causeEnd) == StatusEnd::Outcome::Abandoned,
              "no_ender cause: the cause changes neither the end's name, its row source nor its outcome; a mixed "
              "order keeps no_ender for the remaining quest only");
    }
    {
        std::size_t own = 0;
        for (QuestOrderEnd const end : {QuestOrderEnd::Done, QuestOrderEnd::Arrived, QuestOrderEnd::Time,
                                        QuestOrderEnd::Dry, QuestOrderEnd::Replaced, QuestOrderEnd::NoEnder,
                                        QuestOrderEnd::Bags, QuestOrderEnd::Danger, QuestOrderEnd::EnderAway})
            own += X::OwnEnd(QuestOrderEndName(end), X::OutcomeOf(end)) == end;
        Check(own == 9 && !X::OwnEnd(nullptr, StatusEnd::Outcome::Ordered) &&
                  !X::OwnEnd("order", StatusEnd::Outcome::Ordered) &&
                  !X::OwnEnd("dry", StatusEnd::Outcome::Interrupted) &&
                  !X::OwnEnd("replaced", StatusEnd::Outcome::Interrupted) &&
                  !X::OwnEnd("switch", StatusEnd::Outcome::Interrupted),
              "own end: each end's word with its outcome is the order's own end; a status taken over (an order, a "
              "switch, an interruption) is none");
    }
}

// WQ18b part 3 (fault F4): an order at NPCs. Its bounds last the look time longer and its stay restarts at each count
// of the log; it walks to the nearest spot of an expected need that is open, within its field
void NpcOrders()
{
    constexpr std::uint32_t STAY_MS = 15 * 1000;     // 0.25 min
    constexpr std::uint32_t WALK_MS = 2 * 6 * 1000;  // twice 0.1 min
    QuestOrderRun run;
    run.order.word = QuestOrderWord::HandIn;
    run.order.mapId = MAP_A;
    run.order.x = 150.0f;
    run.order.y = 150.0f;
    run.order.cell = FieldCellKeyAt(MAP_A, 150.0f, 150.0f);
    run.order.minutes = 0.25f;
    run.order.walkMinutes = 0.1f;
    run.order.expected = {{7, HAND_IN, 1}, {8, TAKE, 1}};
    run.open = {{7, HAND_IN, 1}, {8, TAKE, 1}};
    run.startedAt = run.lastCount = 1000;
    bool const walk = !X::End(run, 1000 + WALK_MS + STAY_MS + X::LOOK_MS - 1, false) &&
                      X::End(run, 1000 + WALK_MS + STAY_MS + X::LOOK_MS, false) == QuestOrderEnd::Time;
    run.arrivedAt = 5000;
    bool const look =
        !X::End(run, 5000 + X::LOOK_MS - 1, false) && X::End(run, 5000 + X::LOOK_MS, false) == QuestOrderEnd::NoEnder;
    bool const clock = !X::End(run, 5000 + STAY_MS + X::LOOK_MS - 1, true) &&
                       X::End(run, 5000 + STAY_MS + X::LOOK_MS, true) == QuestOrderEnd::Time;
    run.lastCount = run.lastFound = 40000;  // the hand-in came: the log is counted, the take is still open
    run.open[0].left = 0;
    bool const restarted = !X::End(run, 40000 + STAY_MS + X::LOOK_MS - 1, true) &&
                           X::End(run, 40000 + STAY_MS + X::LOOK_MS, true) == QuestOrderEnd::Time &&
                           X::End(run, 40000 + X::LOOK_MS, false) == QuestOrderEnd::Dry;
    QuestOrderRun field = run;
    field.order.word = QuestOrderWord::Field;
    field.open[0].left = 1;
    bool const planned = !X::End(field, 5000 + STAY_MS - 1, true) &&
                         X::End(field, 5000 + STAY_MS, true) == QuestOrderEnd::Time &&
                         X::End(field, 40000 + 1, true) == QuestOrderEnd::Time;
    Check(walk && look && clock && restarted && planned,
          "an order at NPCs: its walk's bound and its stay last the look time longer, so the look ends it (no_ender, "
          "dry) before the clock; a count of the log restarts its stay; a field's stay is the planned one from the "
          "arrival (mutants: End without NpcSlackMs, the stay from the arrival only)");

    run.open = {{7, HAND_IN, 1}, {8, TAKE, 1}};
    std::vector<X::NpcSpot> const spots = {{7, HAND_IN, 180.0f, 150.0f, 5.0f},
                                           {8, TAKE, 120.0f, 150.0f, 6.0f},
                                           {9, HAND_IN, 151.0f, 150.0f, 0.0f},  // no need the order expects
                                           {8, TAKE, 450.0f, 150.0f, 0.0f}};    // beyond the reach
    bool const nearest = X::NearestSpot(run.order, NO_NODES, run.open, spots, 170.0f, 150.0f) == std::size_t{0} &&
                         X::NearestSpot(run.order, NO_NODES, run.open, spots, 125.0f, 150.0f) == std::size_t{0} &&
                         X::NearestSpot(run.order, NO_NODES, run.open, spots, 440.0f, 150.0f) == std::size_t{0};
    // part 4: a field order walks to its NPCs too and, with none open, to its place; an order at NPCs stays
    bool const fieldToo = X::NearestSpot(field.order, NO_NODES, field.open, spots, 125.0f, 150.0f) == std::size_t{0};
    std::optional<X::OrderAim> const toEnder = X::AimOf(field.order, NO_NODES, field.open, spots, 125.0f, 150.0f);
    field.open[0].left = field.open[1].left = 0;
    std::optional<X::OrderAim> const toPlace = X::AimOf(field.order, NO_NODES, field.open, spots, 125.0f, 150.0f);
    run.open[0].left = 0;
    bool const next = X::NearestSpot(run.order, NO_NODES, run.open, spots, 180.0f, 150.0f) == std::size_t{1};
    run.open[1].left = 0;
    bool const none = !X::NearestSpot(run.order, NO_NODES, run.open, spots, 180.0f, 150.0f);
    bool const aims = toEnder && toEnder->npc && toEnder->x == 180.0f && toEnder->z == 5.0f && toPlace &&
                      !toPlace->npc && toPlace->x == 150.0f && toPlace->y == 150.0f &&
                      !X::AimOf(run.order, NO_NODES, run.open, spots, 180.0f, 150.0f);
    std::vector<X::NpcSpot> const away = {{8, TAKE, 450.0f, 150.0f, 0.0f}};
    run.open = {{7, HAND_IN, 1}, {8, TAKE, 1}};
    bool const keepsPlace = !X::NearestSpot(run.order, NO_NODES, run.open, away, 180.0f, 150.0f);
    Check(nearest && next && none && fieldToo && aims && keepsPlace,
          "an order walks to the nearest spot of an expected hand-in still open, of its place, then to its "
          "takes'; a need done sends it on to the next NPC; with none a field order goes to its place and an order at "
          "NPCs stays (mutants: NearestSpot for orders at NPCs only, the nearest spot whatever its need)");
}

// WQ18b part 4 (lab13, 2026-11-25: quest 313 ready, its ender 122 yards from the field order's place, beyond the giver
// search; the order ended no_ender twice and the quest was abandoned). The harness's own executor round an order's
// aim: each tick an NPC within reach that gives closes its need (the hand-in, the take), at the place the field's work
// earns a credit every creditTicks ticks (0: none), a change counts the log and asks AimOf again (a new aim is a new
// walk: the arrival is taken again), the bot steps to its aim and arrives within ten yards, and End speaks
constexpr float WALK_STEP = 14.0f;    // 7 yards a second, a tick of 2 s
constexpr float WALK_ARRIVE = 10.0f;  // the executor's arrival
constexpr float NPC_REACH = 20.0f;    // an NPC this near gives for certain (the game's search reaches farther)
constexpr std::uint32_t WALK_LIMIT_TICKS = 1800;  // an hour
constexpr std::size_t ENDER_WALKS = 600;

struct AimWalk
{
    std::optional<QuestOrderEnd> end;
    float x{0.0f};
    float y{0.0f};
    std::vector<std::uint32_t> handed;  // the quests handed in
    std::vector<std::uint32_t> rows;    // the quests a no_ender end gives up
};

template <typename Gives>
AimWalk WalkAims(QuestOrderRun& run, std::vector<X::NpcSpot> const& spots, X::NodeView const& view, Gives const& gives,
                 float x, float y, std::uint32_t creditTicks)
{
    AimWalk walk;
    std::uint32_t now = 1000;
    run.startedAt = run.lastCount = now;
    float toX = run.order.x;
    float toY = run.order.y;
    bool atNpc = false;
    auto const walkMinutes = [&]() { return static_cast<float>(Yards(x, y, toX, toY)) / 7.0f / 60.0f; };
    auto const aim = [&]()
    {
        std::optional<X::OrderAim> const next = X::AimOf(run.order, view, run.open, spots, x, y);
        if (!next)
            return;
        atNpc = next->npc;
        run.aimNpc = next->npc;
        if (Yards(next->x, next->y, toX, toY) <= 1.0)
            return;
        toX = next->x;
        toY = next->y;
        X::NewAim(run);
        run.order.walkMinutes = walkMinutes();
    };
    run.order.walkMinutes = walkMinutes();
    aim();
    for (std::uint32_t tick = 1; tick <= WALK_LIMIT_TICKS; ++tick)
    {
        now += TICK_MS;
        bool changed = false;
        bool finding = false;
        for (X::NpcSpot const& spot : spots)
            if (gives(spot) && Yards(x, y, spot.x, spot.y) <= NPC_REACH)
                for (QuestOrderOpen& need : run.open)
                    if (need.left && need.quest == spot.quest && need.objective == spot.objective)
                    {
                        need.left = 0;
                        if (spot.objective == HAND_IN)
                        {
                            ++run.handIns;
                            walk.handed.push_back(spot.quest);
                        }
                        else
                            ++run.takes;
                        changed = true;
                    }
        if (run.arrivedAt && !atNpc && creditTicks && tick % creditTicks == 0)
            for (QuestOrderOpen& need : run.open)
                if (need.left && need.objective != HAND_IN && need.objective != TAKE)
                {
                    --need.left;
                    ++run.placeCredits;
                    changed = finding = true;
                    break;
                }
        if (changed)
        {
            run.lastFound = run.lastCount = now;
            aim();
        }
        if (!run.arrivedAt && Yards(x, y, toX, toY) <= WALK_ARRIVE)
            run.arrivedAt = now;
        if (X::PointNow(run, static_cast<float>(Yards(x, y, toX, toY))))
            run.pointAt = now;
        if (std::optional<QuestOrderEnd> const found = X::End(run, now, finding))
        {
            walk.end = X::NameEnd(
                run, *found, [](std::uint32_t) { return false; },
                [&](std::uint32_t quest) { return X::EnderElsewhere(run.order, view, spots, quest, x, y); });
            if (walk.end == QuestOrderEnd::NoEnder)
                walk.rows = X::NoEnderQuests(run);
            break;
        }
        if (!run.arrivedAt)
        {
            double const left = Yards(x, y, toX, toY);
            double const step = std::min<double>(WALK_STEP, left);
            x += static_cast<float>((toX - x) * step / left);
            y += static_cast<float>((toY - y) * step / left);
        }
    }
    walk.x = x;
    walk.y = y;
    return walk;
}

// Generated orders with one to three NPCs (enders and givers; nine in ten held by the order's node, up to 180 yards
// from its point, the rest up to 300 yards off; three in four giving), field orders with work at the place among them,
// each walked from up to 300 yards off
void EnderWalks(std::uint32_t seed)
{
    Gen gen{std::mt19937(seed ^ 0x51ED270Bu)};
    Invariant bounded("part 4: every walked order ends");
    Invariant atEnder(
        "part 4: a no_ender end gives up only a quest whose ender the bot stands at, or that has none of "
        "the order's place");
    Invariant handed(
        "part 4: with every ender of the place taking its quest, no such hand-in is left when the look "
        "ends the order");
    Invariant done("part 4: an order whose NPCs are all of its place and give, with its place's credits, ends done");
    std::size_t noEnders = 0;
    std::size_t dones = 0;
    std::size_t fieldHandIns = 0;
    for (std::size_t at = 0; at < ENDER_WALKS; ++at)
    {
        QuestOrderRun run;
        QuestOrder& order = run.order;
        bool const field = gen.Chance(0.7f);
        std::int32_t const cellX = gen.Int(CELL_LOW + 2, CELL_HIGH - 2);
        std::int32_t const cellY = gen.Int(CELL_LOW + 2, CELL_HIGH - 2);
        order.word = field ? QuestOrderWord::Field : QuestOrderWord::HandIn;
        order.end = QuestOrderEnd::Done;
        order.mapId = MAP_A;
        order.x = (static_cast<float>(cellX) + (field ? gen.Real(0.05f, 0.95f) : 0.5f)) * 100.0f;
        order.y = (static_cast<float>(cellY) + (field ? gen.Real(0.05f, 0.95f) : 0.5f)) * 100.0f;
        order.cell = FieldCellKeyAt(MAP_A, order.x, order.y);
        order.node = NODE_A;
        order.minutes = field ? 5.0f : 0.25f;
        std::vector<X::NpcSpot> spots;
        std::vector<FieldSpawn> spawns;
        Members members;
        auto const member = [&members](X::NpcSpot const& spot)
        { return members.count({NODE_A, spot.isObject ? FieldKind::Object : FieldKind::Creature, spot.spawn}) > 0; };
        std::set<std::uint32_t> giving;
        bool allGive = true;
        bool endersGive = true;
        int const npcs = gen.Int(1, 3);
        for (int n = 0; n < npcs; ++n)
        {
            std::uint32_t const quest = FIRST_QUEST + static_cast<std::uint32_t>(n);
            std::uint32_t const objective = gen.Chance(0.7f) ? HAND_IN : TAKE;
            bool const held = gen.Chance(0.9f);
            bool const gives = gen.Chance(0.75f);
            bool const object = gen.Chance(0.2f);
            // its spot: a member of the order's node up to 180 yards from its point (beyond the reach too), or a spawn
            // the node does not hold up to 300 yards off
            float const angle = gen.Real(0.0f, 6.2831853f);
            float const yards = gen.Real(0.0f, held ? 180.0f : 300.0f);
            float const spotX = order.x + yards * std::cos(angle);
            float const spotY = order.y + yards * std::sin(angle);
            std::uint32_t const guid = static_cast<std::uint32_t>(n + 1);
            spawns.push_back(
                MakeSpawn(object ? FieldKind::Object : FieldKind::Creature, 3000 + guid, MAP_A, spotX, spotY));
            spawns.back().guid = guid;
            if (held)
                members.insert({NODE_A, spawns.back().kind, guid});
            order.expected.push_back({quest, objective, 1});
            run.open.push_back({quest, objective, 1});
            spots.push_back({quest, objective, spotX, spotY, 0.0f, guid, object});
            if (gives)
                giving.insert(quest);
            allGive = allGive && held && gives;
            endersGive = endersGive && (objective != HAND_IN || !held || gives);
            fieldHandIns += field && held && objective == HAND_IN ? 1 : 0;
        }
        std::uint32_t const credits = field && gen.Chance(0.8f) ? static_cast<std::uint32_t>(gen.Int(1, 5)) : 0;
        std::uint32_t const creditTicks = credits && gen.Chance(0.8f) ? static_cast<std::uint32_t>(gen.Int(2, 20)) : 0;
        if (credits)
        {
            order.expected.push_back({FIRST_QUEST + 9, 0, credits});
            run.open.push_back({FIRST_QUEST + 9, 0, credits});
        }
        float const x = order.x + gen.Real(-300.0f, 300.0f);
        float const y = order.y + gen.Real(-300.0f, 300.0f);
        NodeTargets const targets = Plant(spawns, members);
        AimWalk const walk = WalkAims(
            run, spots, X::ViewOf(&targets), [&giving](X::NpcSpot const& spot) { return giving.count(spot.quest) > 0; },
            x, y, creditTicks);
        bounded.Note(walk.end.has_value(), at, "no end within an hour");
        if (!walk.end)
            continue;
        noEnders += *walk.end == QuestOrderEnd::NoEnder ? 1 : 0;
        dones += *walk.end == QuestOrderEnd::Done ? 1 : 0;
        for (std::uint32_t const quest : walk.rows)
        {
            bool ofPlace = false;
            bool stoodAt = false;
            for (X::NpcSpot const& spot : spots)
                if (spot.quest == quest && spot.objective == HAND_IN && member(spot))
                {
                    ofPlace = true;
                    stoodAt = stoodAt || Yards(walk.x, walk.y, spot.x, spot.y) <= NPC_REACH + 0.01;
                }
            atEnder.Note(!ofPlace || stoodAt, at, "quest " + std::to_string(quest) + " given up away from its ender");
        }
        if (endersGive && (*walk.end == QuestOrderEnd::NoEnder || *walk.end == QuestOrderEnd::Dry))
            for (X::NpcSpot const& spot : spots)
                if (spot.objective == HAND_IN && member(spot))
                    handed.Note(std::find(walk.handed.begin(), walk.handed.end(), spot.quest) != walk.handed.end(), at,
                                "quest " + std::to_string(spot.quest) + " not handed in, end " + Name(walk.end));
        if (allGive && (!credits || creditTicks))
            done.Note(*walk.end == QuestOrderEnd::Done, at, Name(walk.end));
    }
    std::printf("part 4: walked orders=%zu, hand-ins of a field order's place=%zu, ends done %zu, no_ender %zu\n",
                ENDER_WALKS, fieldHandIns, dones, noEnders);
    Report(bounded);
    Report(atEnder);
    Report(handed);
    Report(done);
    Check(noEnders > 0 && dones > 0 && fieldHandIns > 0,
          "the walked orders end no_ender and done, field orders among them");
}

// part 4, the lab's case: a field order at -5470 -520 that expects quest 313's hand-in (its ender at -5473 -642, held
// by the order's node, 122 yards from the place) and two credits of quest 317, the bot 285 yards north of the place
void FieldEnder()
{
    std::vector<FieldSpawn> const npcs = Numbered({MakeSpawn(FieldKind::Creature, 233, MAP_A, -5473.0f, -642.0f),
                                                   MakeSpawn(FieldKind::Creature, 260, MAP_A, -5470.0f, -520.0f),
                                                   MakeSpawn(FieldKind::Creature, 261, MAP_A, -5470.0f, -620.0f),
                                                   MakeSpawn(FieldKind::Creature, 262, MAP_A, -5470.0f, -820.0f)});
    Members members;
    Hold(members, NODE_A, npcs, {0, 1, 2});
    Hold(members, NODE_B, npcs, {3});
    NodeTargets const targets = Plant(npcs, members);
    X::NodeView const view = X::ViewOf(&targets);
    auto const make = []()
    {
        QuestOrderRun run;
        run.order.word = QuestOrderWord::Field;
        run.order.end = QuestOrderEnd::Done;
        run.order.mapId = MAP_A;
        run.order.x = -5470.0f;
        run.order.y = -520.0f;
        run.order.cell = FieldCellKeyAt(MAP_A, -5470.0f, -520.0f);
        run.order.node = NODE_A;
        run.order.minutes = 5.0f;
        run.order.expected = {{313, HAND_IN, 1}, {317, 0, 2}};
        run.open = {{313, HAND_IN, 1}, {317, 0, 2}};
        return run;
    };
    std::vector<X::NpcSpot> const spots = {{313, HAND_IN, -5473.0f, -642.0f, 400.0f, npcs[0].guid, false}};
    QuestOrderRun taken = make();
    std::optional<X::OrderAim> const first = X::AimOf(taken.order, view, taken.open, spots, -5494.0f, -235.0f);
    AimWalk const handedIn =
        WalkAims(taken, spots, view, [](X::NpcSpot const&) { return true; }, -5494.0f, -235.0f, 10);
    Check(first && first->npc && first->y == -642.0f && handedIn.end == QuestOrderEnd::Done && taken.handIns == 1 &&
              taken.placeCredits == 2 && handedIn.rows.empty(),
          "part 4, the lab's case: a field order whose ready quest's ender stands 122 yards from its place walks to "
          "the ender first, hands in, works its field and ends done (mutant: NearestSpot for orders at NPCs only)");
    QuestOrderRun refused = make();
    AimWalk const failed =
        WalkAims(refused, spots, view, [](X::NpcSpot const&) { return false; }, -5494.0f, -235.0f, 10);
    Check(failed.end == QuestOrderEnd::NoEnder && failed.rows == std::vector<std::uint32_t>{313} &&
              Yards(failed.x, failed.y, -5473.0, -642.0) <= WALK_ARRIVE + 1.0,
          "part 4: an ender that does not take the quest: no_ender at the ender after the look time, its one row");

    // The end's name: the bot at quest 60's ender; quest 61's stands 100 yards off, held by the node, quest 62's is
    // another node's
    std::vector<X::NpcSpot> const enders = {{60, HAND_IN, -5470.0f, -520.0f, 0.0f, npcs[1].guid, false},
                                            {61, HAND_IN, -5470.0f, -620.0f, 0.0f, npcs[2].guid, false},
                                            {62, HAND_IN, -5470.0f, -820.0f, 0.0f, npcs[3].guid, false}};
    auto const noBags = [](std::uint32_t) { return false; };
    QuestOrderRun three = make();
    three.order.expected = {{60, HAND_IN, 1}, {61, HAND_IN, 1}, {62, HAND_IN, 1}};
    three.open = {{60, HAND_IN, 1}, {61, HAND_IN, 1}, {62, HAND_IN, 1}};
    QuestOrderEnd const named =
        X::NameEnd(three, QuestOrderEnd::NoEnder, noBags, [&](std::uint32_t quest)
                   { return X::EnderElsewhere(three.order, view, enders, quest, -5465.0f, -520.0f); });
    bool const rows = named == QuestOrderEnd::NoEnder && X::NoEnderQuests(three) == std::vector<std::uint32_t>{60, 62};
    QuestOrderRun away = make();
    away.order.expected = {{61, HAND_IN, 1}};
    away.open = {{61, HAND_IN, 1}};
    bool const dry = X::NameEnd(away, QuestOrderEnd::NoEnder, noBags, [&](std::uint32_t quest)
                                { return X::EnderElsewhere(away.order, view, enders, quest, -5465.0f, -520.0f); }) ==
                         QuestOrderEnd::Dry &&
                     X::NoEnderQuests(away).empty();
    Check(rows && dry,
          "part 4: a no_ender end names the hand-in whose ender the bot stands at and the one with no ender of the "
          "place, not the one whose ender stands elsewhere there; with only such left the end is dry with no row "
          "(mutant: NameEnd without the ender's place)");
}

// WQ18c (WQ.44 item 2): a planned take that ends without the accept is one give-up of its quest (cannot_take),
// written by one rule at the order's own end where the bot stands at the giver
void RefusedTakeCases()
{
    constexpr std::uint32_t QUEST_A = 80;
    constexpr std::uint32_t QUEST_B = 81;
    constexpr std::uint32_t QUEST_C = 82;  // a hand-in on the same order, its ender beside the givers
    constexpr float GIVER_X = -8903.0f;
    constexpr float GIVER_Y = -163.0f;
    constexpr std::uint32_t HORIZON_MS = 20 * 60 * 1000;  // past every bound of the orders below
    std::vector<X::NpcSpot> const spots = {{QUEST_A, TAKE, GIVER_X, GIVER_Y, 0.0f},
                                           {QUEST_B, TAKE, GIVER_X + 4.0f, GIVER_Y, 0.0f},
                                           {QUEST_C, HAND_IN, GIVER_X, GIVER_Y + 4.0f, 0.0f}};
    std::set<std::uint32_t> taken;   // in the log
    std::set<std::uint32_t> denied;  // the take test denies it now (a full log, grey, given up)
    float botX = GIVER_X + 2.0f;     // beside the givers
    float const botY = GIVER_Y;
    auto const takeable = [&taken](std::uint32_t quest) { return taken.count(quest) == 0; };
    auto const atGiver = [&spots, &botX, botY](std::uint32_t quest) { return X::AtGiver(spots, quest, botX, botY); };
    auto const mayTake = [&taken, &denied](std::uint32_t quest)
    { return taken.count(quest) == 0 && denied.count(quest) == 0; };
    auto const orderOf = [](QuestOrderWord word, std::vector<QuestOrderNeed> expected)
    {
        QuestOrder order;
        order.word = word;
        order.end = QuestOrderEnd::Done;
        order.mapId = MAP_A;
        order.x = GIVER_X;
        order.y = GIVER_Y;
        order.cell = FieldCellKeyAt(MAP_A, order.x, order.y);
        order.expected = std::move(expected);
        order.walkMinutes = 1.0f;
        order.minutes = 5.0f;
        return order;
    };
    // The order's run at its place, counted as the executor counts it: the log's needs (open), then the takes
    auto const runOf = [&takeable](QuestOrder const& order, std::vector<QuestOrderOpen> open)
    {
        QuestOrderRun run;
        run.order = order;
        run.startedAt = run.lastCount = X::Stamp(1000);
        run.arrivedAt = X::Stamp(2000);
        run.open = std::move(open);
        X::OpenTakes(run.open, run.order, takeable);
        return run;
    };
    // Ticks every TICK_MS with nothing found, as the executor's, until the order's end
    auto const endOf = [](QuestOrderRun const& run)
    {
        for (std::uint32_t now = 2000; now <= 2000 + HORIZON_MS; now += TICK_MS)
            if (std::optional<QuestOrderEnd> const end = X::End(run, now, false))
                return *end;
        return QuestOrderEnd::Replaced;
    };
    using Quests = std::vector<std::uint32_t>;
    auto const rows = [&atGiver, &mayTake](QuestOrderRun const& run, QuestOrderEnd end)
    { return X::RefusedTakes(run, end, atGiver, mayTake); };

    // C1: the giver reached, the quest not offered: the order ends dry after the look time, one row for the quest
    std::size_t c1 = 0;
    for (QuestOrderWord const word : {QuestOrderWord::HandIn, QuestOrderWord::Field})
    {
        QuestOrderRun const one = runOf(orderOf(word, {{QUEST_A, TAKE, 1}}), {});
        QuestOrderRun const two = runOf(orderOf(word, {{QUEST_A, TAKE, 1}, {QUEST_B, TAKE, 1}}), {});
        QuestOrderRun twice = runOf(orderOf(word, {{QUEST_A, TAKE, 1}, {QUEST_A, TAKE, 1}}), {});
        twice.open.push_back({QUEST_A, TAKE, 1});  // a count that listed it twice
        c1 += endOf(one) == QuestOrderEnd::Dry && rows(one, QuestOrderEnd::Dry) == Quests{QUEST_A} &&
              X::OutcomeOf(QuestOrderEnd::Dry) == StatusEnd::Outcome::TimedOut && endOf(two) == QuestOrderEnd::Dry &&
              rows(two, QuestOrderEnd::Dry) == (Quests{QUEST_A, QUEST_B}) && endOf(twice) == QuestOrderEnd::Dry &&
              rows(twice, QuestOrderEnd::Dry) == Quests{QUEST_A};
    }
    Check(c1 == 2,
          "refused take: a planned take whose giver is reached and does not offer the quest ends dry (an order at "
          "NPCs and a field order) with one cannot_take give-up per quest, two quests two, a quest listed twice one "
          "(mutants: no de-duplication; dry gives up no take)");

    // C2: a refused accept (the menu lists the quest, the game refuses it) leaves the take open, as a giver that does
    // not offer it: the same run, the same end, the same row. No second writer exists (NoteRefusedTake is gone)
    {
        QuestOrderRun const refused = runOf(orderOf(QuestOrderWord::HandIn, {{QUEST_A, TAKE, 1}}), {});
        Check(endOf(refused) == QuestOrderEnd::Dry && rows(refused, QuestOrderEnd::Dry) == Quests{QUEST_A},
              "refused take: a refused accept and a giver that offers nothing end alike, one give-up at the order's "
              "end");
    }

    // C3: no other end, and no other need, writes the row
    {
        QuestOrderRun const open = runOf(orderOf(QuestOrderWord::HandIn, {{QUEST_A, TAKE, 1}}), {});
        std::size_t none = 0;
        for (QuestOrderEnd const end : {QuestOrderEnd::Done, QuestOrderEnd::Arrived, QuestOrderEnd::Replaced,
                                        QuestOrderEnd::Bags, QuestOrderEnd::EnderAway})
            none += rows(open, end).empty() && !X::GivesUpTakes(end);
        QuestOrderRun walking = open;
        walking.arrivedAt = 0;
        bool const beforeArrival = rows(walking, QuestOrderEnd::Time).empty();
        bool const timeAtGiver = rows(open, QuestOrderEnd::Time) == Quests{QUEST_A};
        Check(none == 5 && beforeArrival && timeAtGiver,
              "refused take: done, arrived, replaced and bags write no row; time writes one at the giver after the "
              "arrival and none on the way (mutant: every end gives up its takes)");

        botX = GIVER_X + 200.0f;  // the field's place, away from the giver
        QuestOrderRun const field = runOf(orderOf(QuestOrderWord::Field, {{QUEST_A, TAKE, 1}}), {});
        bool const away = endOf(field) == QuestOrderEnd::Dry && rows(field, QuestOrderEnd::Dry).empty() &&
                          rows(field, QuestOrderEnd::Time).empty();
        botX = GIVER_X + 2.0f;
        taken = {QUEST_A};
        QuestOrderRun const tookA =
            runOf(orderOf(QuestOrderWord::HandIn, {{QUEST_A, TAKE, 1}, {QUEST_B, TAKE, 1}}), {});
        bool const tookOne = rows(tookA, QuestOrderEnd::Dry) == Quests{QUEST_B};
        QuestOrderRun stale = open;  // the take came in this tick, after the last count
        bool const staleTaken = rows(stale, QuestOrderEnd::Dry).empty();
        taken.clear();
        stale.open.front().left = 0;
        bool const closed = rows(stale, QuestOrderEnd::Dry).empty();
        denied = {QUEST_A};
        bool const deniedNow = rows(open, QuestOrderEnd::Dry).empty();
        denied.clear();
        Check(away && tookOne && staleTaken && closed && deniedNow,
              "refused take: a field order that ends away from the giver writes none; a take that came, a need closed "
              "and a take the take test now denies (a full log, grey, given up: no refusal of the giver) write none "
              "(mutants: RefusedTakes takes closed needs; mayTake not asked)");

        QuestOrderRun hub = runOf(orderOf(QuestOrderWord::HandIn, {{QUEST_C, HAND_IN, 1}, {QUEST_A, TAKE, 1}}),
                                  {{QUEST_C, HAND_IN, 1}});
        bool const noEnder =
            X::NameEnd(hub, QuestOrderEnd::NoEnder, [](std::uint32_t) { return false; }) == QuestOrderEnd::NoEnder &&
            X::NoEnderQuests(hub) == Quests{QUEST_C} && rows(hub, QuestOrderEnd::NoEnder) == Quests{QUEST_A};
        QuestOrderRun const handIn =
            runOf(orderOf(QuestOrderWord::HandIn, {{QUEST_C, HAND_IN, 1}}), {{QUEST_C, HAND_IN, 1}});
        bool const handInNone =
            rows(handIn, QuestOrderEnd::NoEnder).empty() && rows(handIn, QuestOrderEnd::Dry).empty() &&
            !X::AtGiver(spots, QUEST_C, GIVER_X, GIVER_Y + 4.0f) && X::AtGiver(spots, QUEST_A, GIVER_X, GIVER_Y);
        Check(noEnder && handInNone,
              "refused take: a no_ender end at the giver writes the take's row beside its hand-in's; a hand-in is "
              "never a take row, and its ender is no giver (mutant: RefusedTakes takes hand-ins)");
    }

    // C4: the door writes once per end: the ticks before the end write nothing, the end its rows once
    {
        QuestOrderRun const run = runOf(orderOf(QuestOrderWord::HandIn, {{QUEST_A, TAKE, 1}, {QUEST_B, TAKE, 1}}), {});
        std::size_t written = 0;
        std::size_t ends = 0;
        for (std::uint32_t now = 2000; now <= 2000 + HORIZON_MS && !ends; now += TICK_MS)
            if (std::optional<QuestOrderEnd> const end = X::End(run, now, false))
            {
                ++ends;
                written += rows(run, *end).size();
            }
        Check(ends == 1 && written == 2 && rows(run, QuestOrderEnd::Dry) == rows(run, QuestOrderEnd::Dry),
              "refused take: one end, one row per open take, the same rows however often the rule is asked");
    }
}

// WQ38: the stall sum against the harness's own count. Per quest: the ordered milliseconds since its last credit, each
// pause between two ordered ticks of the quest counted at most 5 s (a tick off the order counts nothing); a credit (its
// progress rose) zeroes the count; a row when the count reaches 10 minutes, then 20, 40 ... after that credit, with the
// count's whole minutes
struct StallModel
{
    std::uint32_t progress{0};
    std::uint32_t count{0};
    std::uint32_t next{0};
    std::uint32_t last{0};
    bool seen{false};
};

std::optional<std::uint32_t> ModelTick(StallModel& m, std::uint32_t progress, std::uint32_t now, std::uint32_t limit)
{
    constexpr std::uint32_t GAP = 5000;
    if (!m.next)
        m.next = limit;
    m.count += m.seen ? std::min(now - m.last, GAP) : 0;
    m.seen = true;
    m.last = now;
    bool const credit = progress > m.progress;
    m.progress = progress;
    if (credit)
    {
        m.count = 0;
        m.next = limit;
        return std::nullopt;
    }
    if (m.count < m.next)
        return std::nullopt;
    m.next *= 2;
    return m.count / Planner::QuestFailRows::MINUTE_MS;
}

void StallRows(std::uint32_t seed)
{
    namespace F = Planner::QuestFailRows;
    constexpr std::uint32_t QUEST = 7;
    constexpr std::uint32_t OTHER = 8;
    constexpr std::uint32_t START = 1000;
    std::uint32_t const limit = F::LimitMs(false);
    Check(limit == 10 * Planner::QuestFailRows::MINUTE_MS && F::LimitMs(true) == 2 * Planner::QuestFailRows::MINUTE_MS,
          "stall: the limit is 10 minutes, 2 under shortgiveup");
    // Ordered 2 s ticks without a credit: the first row at 10 minutes and not a tick before, then at 20 and 40
    {
        F::Sums sums;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> rows;  // tick, minutes
        for (std::uint32_t tick = 0; tick <= 45 * 30; ++tick)
            if (std::optional<F::Row> const row = F::Tick(sums, QUEST, 3, START + tick * TICK_MS, limit))
                rows.emplace_back(tick, row->minutes);
        Check(rows.size() == 3 && rows[0] == std::make_pair(300u, 10u) && rows[1] == std::make_pair(600u, 20u) &&
                  rows[2] == std::make_pair(1200u, 40u),
              "stall: rows at 10, 20 and 40 ordered minutes without a credit, none between");
    }
    // A credit at 9 minutes: no row at 10; the next 10 minutes after the credit
    {
        F::Sums sums;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> rows;
        for (std::uint32_t tick = 0; tick <= 30 * 30; ++tick)
        {
            std::uint32_t const progress = tick >= 270 ? 4 : 3;
            if (std::optional<F::Row> const row = F::Tick(sums, QUEST, progress, START + tick * TICK_MS, limit))
                rows.emplace_back(tick, row->minutes);
        }
        Check(rows.size() == 2 && rows[0] == std::make_pair(570u, 10u) && rows[1] == std::make_pair(870u, 20u),
              "stall: a credit at 9 minutes zeroes the sum: the row 10 minutes after it, then 20");
    }
    // A credit after the first row: the next row 10 minutes after the credit, not at the doubling
    {
        F::Sums sums;
        std::vector<std::uint32_t> ticks;
        for (std::uint32_t tick = 0; tick <= 25 * 30; ++tick)
            if (F::Tick(sums, QUEST, tick >= 400 ? 4 : 3, START + tick * TICK_MS, limit))
                ticks.push_back(tick);
        Check(ticks == std::vector<std::uint32_t>{300, 700}, "stall: a credit after a row starts the 10 minutes anew");
    }
    // Time off the order: 5 minutes ordered, 30 minutes on something else, then ordered again: the pause adds 5 s
    {
        F::Sums sums;
        std::uint32_t rows = 0;
        std::uint32_t now = START;
        for (std::uint32_t tick = 0; tick < 150; ++tick, now += TICK_MS)
            rows += F::Tick(sums, QUEST, 3, now, limit) ? 1 : 0;
        now += 30 * Planner::QuestFailRows::MINUTE_MS;
        std::uint32_t firstRow = 0;
        for (std::uint32_t tick = 0; tick < 160 && !firstRow; ++tick, now += TICK_MS)
            if (F::Tick(sums, QUEST, 3, now, limit))
                firstRow = tick + 1;
        // 149 x 2 s before the pause, 5 s for it, then 2 s a tick: 298 + 5 + 149 x 2 = 601 s at the 150th
        Check(rows == 0 && firstRow == 150, "stall: time off the order adds at most 5 s, row after " +
                                                std::to_string(firstRow) + " ticks back on it");
    }
    // Pauses over 5 s on the order (a fight, a rest): each adds 5 s
    {
        F::Sums sums;
        std::uint32_t now = START;
        std::uint32_t ticks = 0;
        bool row = false;
        for (; !row && ticks < 1000; now += 20 * 1000)
        {
            ++ticks;
            row = F::Tick(sums, QUEST, 3, now, limit).has_value();
        }
        Check(row && ticks == 121,
              "stall: 20 s pauses count 5 s each: the row at the 121st tick, it came at " + std::to_string(ticks));
    }
    // The shortened limit (shortgiveup): the row at 2 minutes
    {
        F::Sums sums;
        std::uint32_t at = 0;
        for (std::uint32_t tick = 0; tick <= 100 && !at; ++tick)
            if (F::Tick(sums, QUEST, 0, START + tick * TICK_MS, F::LimitMs(true)))
                at = tick;
        Check(at == 60, "stall: under shortgiveup the row at 2 minutes");
    }
    // Two quests count apart; a quest gone from the log is forgotten and starts at zero when it is back
    {
        F::Sums sums;
        for (std::uint32_t tick = 0; tick < 300; ++tick)
        {
            F::Tick(sums, QUEST, 0, START + tick * TICK_MS, limit);
            F::Tick(sums, OTHER, 0, START + tick * TICK_MS, limit);
        }
        F::KeepLogged(sums, [](std::uint32_t quest) { return quest != OTHER; });
        bool const kept = sums.quests.size() == 1 && sums.quests[0].quest == QUEST;
        bool const row = F::Tick(sums, QUEST, 0, START + 600 * TICK_MS, limit).has_value();
        bool const anew = !F::Tick(sums, OTHER, 0, START + 600 * TICK_MS, limit).has_value();
        Check(kept && row && anew, "stall: quests count apart; a quest gone from the log is forgotten");
    }
    // Two ticks in one millisecond (two objectives of one quest) add nothing the second time
    {
        F::Sums sums;
        std::uint32_t at = 0;
        for (std::uint32_t tick = 0; tick <= 400 && !at; ++tick)
        {
            std::uint32_t const now = START + tick * TICK_MS;
            bool const row = F::Tick(sums, QUEST, 0, now, limit).has_value();
            if (F::Tick(sums, QUEST, 0, now, limit) || row)
                at = tick;
        }
        Check(at == 300, "stall: a second tick in the same millisecond counts nothing");
    }
    // Generated timelines: ticks on and off orders, pauses, credits, quests leaving the log; the rule's rows are the
    // model's rows
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> roll(0, 999);
    std::size_t timelines = 0;
    std::size_t rowsSeen = 0;
    std::string firstBad;
    constexpr std::size_t TIMELINES = 300;
    for (std::size_t t = 0; t < TIMELINES && firstBad.empty(); ++t)
    {
        F::Sums sums;
        std::map<std::uint32_t, StallModel> model;
        std::map<std::uint32_t, std::uint32_t> progress;
        std::uint32_t const lim = F::LimitMs(roll(rng) < 200);
        std::uint32_t now = static_cast<std::uint32_t>(roll(rng)) * 1000u + 1u;
        for (std::size_t step = 0; step < 4000 && firstBad.empty(); ++step)
        {
            int const r = roll(rng);
            now += r < 900 ? TICK_MS : (r < 980 ? static_cast<std::uint32_t>(roll(rng)) * 60u : 600000u);
            std::uint32_t const quest = 1 + static_cast<std::uint32_t>(roll(rng) % 3);
            if (roll(rng) < 3)
                progress[quest] += 1;
            if (roll(rng) < 1)
            {
                progress.erase(quest);
                model.erase(quest);
                F::KeepLogged(sums, [quest](std::uint32_t q) { return q != quest; });
                continue;
            }
            std::optional<std::uint32_t> const want = ModelTick(model[quest], progress[quest], now, lim);
            std::optional<F::Row> const got = F::Tick(sums, quest, progress[quest], now, lim);
            bool const same =
                want.has_value() == got.has_value() && (!got || (got->quest == quest && got->minutes == *want));
            rowsSeen += got ? 1 : 0;
            if (!same)
                firstBad = " first wrong: timeline " + std::to_string(t) + " step " + std::to_string(step);
        }
        timelines += firstBad.empty() ? 1 : 0;
    }
    Check(timelines == TIMELINES && rowsSeen > 100,
          "stall: " + std::to_string(timelines) + " of 300 generated timelines give the model's rows (seed " +
              std::to_string(seed) + ", " + std::to_string(rowsSeen) + " rows)" + firstBad);
}

// WQ38: the abandon's done share and the two rows' amounts
// questing WQ33: a model of the order's look and hold over one field. The look takes the nearest target the order
// takes (X::Pick over the open needs) that is not one of the last four passed over (the executor's ring of
// QuestExec::PASSED_TARGETS); a target without a stand point is refused and passed over (the rules count it), one
// with a stand point is worked (its act clears the count) and credits its need (the recount carries the counts). The
// night lab5-20261125-175728 held one refused crate after another for hours: more of them than the ring holds
struct StandTarget
{
    std::uint32_t need{0};
    float yards{0.0f};
    bool stands{false};
    bool credits{true};  // worked: its act brings a credit (false: a loot without the item)
};

struct StandBound
{
    std::function<bool(std::span<QuestOrderOpen>, std::size_t)> refuse =
        [](std::span<QuestOrderOpen> open, std::size_t need)
    { return need < open.size() && X::StandRefused(open[need].refusals) && X::CloseNeed(open, need); };
    std::function<void(std::span<QuestOrderOpen const>, std::span<QuestOrderOpen>)> carry =
        [](std::span<QuestOrderOpen const> before, std::span<QuestOrderOpen> after)
    { X::CarryRefusals(before, after); };
    std::function<void(std::uint8_t&)> worked = [](std::uint8_t& refusals) { X::StandWorked(refusals); };
};

struct StandSeen
{
    std::vector<int> holds;                 // per need: targets held
    std::vector<int> refused;               // per need: targets refused
    std::vector<int> heldClosed;            // per need: targets held after it closed
    std::vector<int> firstWorked;           // per need: refusals before its first worked target (-1: none worked)
    std::map<std::uint32_t, int> failures;  // per quest: failure rows
    std::vector<QuestOrderOpen> open;
    int looks{0};
};

constexpr int STAND_LOOKS = 200;  // the night's loop ran on: a bound far above the rule's three
constexpr std::size_t STAND_RING = 4;

StandSeen RunStand(std::vector<QuestOrderOpen> open, std::vector<StandTarget> const& targets, StandBound const& bound)
{
    QuestOrder order;
    order.mapId = MAP_A;
    order.x = 50.0f;
    order.y = 50.0f;
    order.cell = FieldCellKeyAt(MAP_A, order.x, order.y);
    X::PickAsk ask;
    ask.x = order.x;
    ask.y = order.y;
    StandSeen seen;
    std::size_t const needs = open.size();
    seen.holds.assign(needs, 0);
    seen.refused.assign(needs, 0);
    seen.heldClosed.assign(needs, 0);
    seen.firstWorked.assign(needs, -1);
    std::vector<bool> used(targets.size(), false);
    std::array<std::size_t, STAND_RING> ring;
    ring.fill(targets.size());
    std::size_t next = 0;
    for (; seen.looks < STAND_LOOKS; ++seen.looks)
    {
        std::vector<X::Candidate> candidates;
        std::vector<std::size_t> of;
        for (std::size_t at = 0; at < targets.size(); ++at)
            if (!used[at] && std::find(ring.begin(), ring.end(), at) == ring.end())
            {
                candidates.push_back(
                    {targets[at].need, FieldKind::Object, 0, MAP_A, order.x + targets[at].yards, order.y});
                of.push_back(at);
            }
        std::optional<std::size_t> const pick = X::Pick(candidates, open, order, NO_NODES, ask);
        if (!pick)
            break;
        std::size_t const at = of[*pick];
        std::uint32_t const need = targets[at].need;
        ++seen.holds[need];
        if (X::StandClosed(open[need].refusals))
            ++seen.heldClosed[need];
        if (!targets[at].stands)
        {
            ++seen.refused[need];
            ring[next] = at;
            next = (next + 1) % STAND_RING;
            if (bound.refuse(open, need))
                ++seen.failures[open[need].quest];
            continue;
        }
        if (seen.firstWorked[need] < 0)
            seen.firstWorked[need] = seen.refused[need];
        bound.worked(open[need].refusals);
        used[at] = true;
        std::vector<QuestOrderOpen> const before = open;
        if (open[need].left && targets[at].credits)
            --open[need].left;
        // the recount after a credit: the log's needs counted again, the counts carried by the rule
        std::vector<QuestOrderOpen> recount = open;
        for (QuestOrderOpen& fresh : recount)
            fresh.refusals = 0;
        bound.carry(before, recount);
        open = recount;
    }
    seen.open = open;
    return seen;
}

// The invariant over the cases; `report` false: the cases are only judged (a mutant's run)
bool StandCases(StandBound const& bound, bool report)
{
    bool all = true;
    auto const check = [&](bool ok, std::string const& what)
    {
        all = all && ok;
        if (report)
            Check(ok, what);
    };
    // Six crates without a stand point (more than the ring holds) and, farther, a reachable target of a second quest
    std::vector<StandTarget> crates;
    for (int i = 0; i < 6; ++i)
        crates.push_back({0, 10.0f + 8.0f * static_cast<float>(i), false});
    std::vector<StandTarget> field = crates;
    field.push_back({1, 95.0f, true});
    StandSeen lost = RunStand({{1, 0, 10}, {2, 0, 1}}, field, bound);
    check(lost.refused[0] == X::STAND_REFUSALS, "WQ33: six refused crates: three refusals, then the need is closed");
    check(X::StandClosed(lost.open[0].refusals), "WQ33: the crates' need is closed");
    check(lost.heldClosed[0] == 0, "WQ33: no crate is held after the need closed");
    check(lost.failures[1] == 1 && lost.failures.size() == 1, "WQ33: exactly one no_stand failure row, its quest's");
    check(lost.open[1].left == 0, "WQ33: the order's other need goes on and is met");
    check(lost.looks < STAND_LOOKS, "WQ33: the look runs out of targets (the order's own end follows)");
    // A reachable crate behind two refused ones is taken before the bound, and its act clears the count (it brings no
    // credit: the act alone clears it)
    std::vector<StandTarget> const mixed = {{0, 10.0f, false}, {0, 18.0f, false}, {0, 26.0f, true, false},
                                            {0, 34.0f, false}, {0, 42.0f, false}, {0, 50.0f, false},
                                            {0, 58.0f, false}};
    StandSeen found = RunStand({{1, 0, 10}}, mixed, bound);
    check(found.firstWorked[0] == 2, "WQ33: the reachable crate is taken after two refusals, before the bound");
    check(found.refused[0] == 2 + X::STAND_REFUSALS, "WQ33: its act cleared the count: three more refusals close it");
    check(found.failures[1] == 1, "WQ33: one failure row after the later three");
    // Two objectives of one quest, both without a stand point: both close, the quest's failure row once
    std::vector<StandTarget> two = crates;
    for (int i = 0; i < 6; ++i)
        two.push_back({1, 12.0f + 8.0f * static_cast<float>(i), false});
    StandSeen both = RunStand({{1, 0, 10}, {1, 1, 5}}, two, bound);
    check(X::StandClosed(both.open[0].refusals) && X::StandClosed(both.open[1].refusals),
          "WQ33: both objectives of the quest close");
    check(both.failures[1] == 1, "WQ33: one failure row for the quest, not one per objective");
    // A credit of the need between refusals (another target counted) starts the count again
    std::vector<QuestOrderOpen> const before = {{1, 0, 10, 2}};
    std::vector<QuestOrderOpen> credited = {{1, 0, 9, 0}};
    std::vector<QuestOrderOpen> same = {{1, 0, 10, 0}};
    bound.carry(before, credited);
    bound.carry(before, same);
    check(credited[0].refusals == 0, "WQ33: a credit clears the need's count");
    check(same[0].refusals == 2, "WQ33: a recount without a credit keeps it");
    return all;
}

void StandBounds()
{
    {
        std::vector<QuestOrderOpen> before(1);
        before[0].quest = 1;
        before[0].left = 2;
        before[0].askedAt = 5000;
        before[0].waitMs = 60000;
        std::vector<QuestOrderOpen> after(1);
        after[0].quest = 1;
        after[0].left = 1;
        X::CarryRefusals(before, after);
        Check(after[0].askedAt == 5000 && after[0].waitMs == 60000, "WQC20: a recount keeps an item's wait");
    }
    StandCases(StandBound{}, true);
    StandBound none;  // today's code before WQ33: a refusal only passes the target over
    none.refuse = [](std::span<QuestOrderOpen>, std::size_t) { return false; };
    Check(!StandCases(none, false), "WQ33: mutant without the bound (the night's endless hold) is caught");
    StandBound forgets;
    forgets.carry = [](std::span<QuestOrderOpen const>, std::span<QuestOrderOpen>) {};
    Check(!StandCases(forgets, false), "WQ33: mutant that forgets the counts at a recount is caught");
    StandBound keeps;
    keeps.carry = [](std::span<QuestOrderOpen const> before, std::span<QuestOrderOpen> after)
    {
        for (std::size_t at = 0; at < after.size() && at < before.size(); ++at)
            after[at].refusals = before[at].refusals;
    };
    Check(!StandCases(keeps, false), "WQ33: mutant that keeps the count over a credit is caught");
    StandBound perQuest;
    perQuest.refuse = [](std::span<QuestOrderOpen> open, std::size_t need)
    { return X::StandRefused(open[need].refusals); };
    Check(!StandCases(perQuest, false), "WQ33: mutant writing a failure row per objective is caught");
    StandBound lasting;
    lasting.worked = [](std::uint8_t&) {};
    Check(!StandCases(lasting, false), "WQ33: mutant whose act keeps the count is caught");
}

// WQ43 (L4): no `time` end while the bot still closes on its aim (it fights on the way and walks on between two
// fights); every order ends: one that stops closing one walk bound after its last new best, one that drifts, walks
// away or fights at random within (start yards / CLOSER_YARDS + 2) bounds plus its fights, one that arrives by its stay
void WalkWhileClosing(std::uint32_t seed)
{
    QuestOrder order;
    order.word = QuestOrderWord::HandIn;
    order.minutes = 0.5f;
    order.walkMinutes = 2.0f;
    order.expected.push_back({7, HAND_IN, 1});
    std::uint32_t const boundMs =
        X::MinutesMs(X::WALK_SLACK * order.walkMinutes + order.minutes) + X::NpcSlackMs(order);
    QuestOrderRun run;
    run.order = order;
    run.open.push_back({7, HAND_IN, 1});
    run.startedAt = 0xFFFFFFFFu - 30000;  // wraps during the walk
    std::uint32_t now = run.startedAt;
    float yards = 1300.0f;
    bool early = false;
    for (int fight = 0; fight < 40 && !early; ++fight)  // a fight of five minutes, then 30 yd on: 200 minutes
    {
        X::NoteCloser(run, yards, now);
        early = X::End(run, now, false).has_value() || X::End(run, now + 5 * X::MS_PER_MINUTE, false).has_value();
        now += 5 * X::MS_PER_MINUTE;
        yards -= 30.0f;
    }
    Check(!early && now - run.startedAt > 3 * boundMs,
          "L4: no time end while the bot closes on its ender between fights of five minutes (bound " +
              std::to_string(boundMs / 1000) + " s)");
    std::uint32_t const last = run.closerAt;
    X::NoteCloser(run, run.bestYards - X::CLOSER_YARDS + 1.0f, last + 1000);
    X::NoteCloser(run, run.bestYards + 50.0f, last + 2000);
    Check(run.closerAt == last && !X::End(run, last + boundMs - 1, false).has_value() &&
              X::End(run, last + boundMs, false) == QuestOrderEnd::Time,
          "L4: nearer by less than a step or walking away restarts nothing: time one bound after the last new best");
    run.arrivedAt = X::Stamp(last + 3000);
    X::NoteCloser(run, 1.0f, last + 3000);
    Check(run.closerAt == last, "L4: after the arrival the walk's bound is not asked");

    Gen gen{std::mt19937(seed ^ 0x43C105E5u)};
    constexpr std::uint32_t MAX_FIGHT_TICKS = 200;
    int unended = 0;
    int closing = 0;
    for (int one = 0; one < 400; ++one)
    {
        QuestOrderRun walk;
        walk.order = order;
        walk.open.push_back({7, HAND_IN, 1});
        walk.startedAt = static_cast<std::uint32_t>(gen.Int(0, 0x7FFFFFFF)) * 2u;
        float const start = gen.Real(20.0f, 2000.0f);
        float const pull = gen.Real(-2.0f, 4.0f);  // yards a tick towards the aim on average; below 0 it walks away
        float left = start;
        std::uint32_t const cap = static_cast<std::uint32_t>(start / X::CLOSER_YARDS + 2.0f) * boundMs +
                                  X::MinutesMs(order.minutes) + X::LOOK_MS + 2 * MAX_FIGHT_TICKS * TICK_MS + TICK_MS;
        std::uint32_t elapsed = 0;
        std::optional<QuestOrderEnd> end;
        int fighting = 0;
        while (!end && elapsed <= cap)
        {
            elapsed += TICK_MS;
            if (fighting > 0)
            {
                --fighting;  // a fight holds the executor: no tick of its own
                continue;
            }
            if (gen.Chance(0.02f))
                fighting = gen.Int(10, static_cast<int>(MAX_FIGHT_TICKS));
            left = std::max(0.0f, left - pull + gen.Real(-6.0f, 6.0f));
            std::uint32_t const at = walk.startedAt + elapsed;
            if (!walk.arrivedAt && left <= 10.0f)
                walk.arrivedAt = X::Stamp(at);
            X::NoteCloser(walk, left, at);
            end = X::End(walk, at, false);
            if (end == QuestOrderEnd::Time && !walk.arrivedAt && at - walk.closerAt < boundMs)
                ++closing;
        }
        unended += end ? 0 : 1;
    }
    Check(unended == 0, "L4: every generated walk ends within its bound (" + std::to_string(unended) + " of 400 not)");
    Check(closing == 0,
          "L4: no generated walk ends time within a bound of its last new best (" + std::to_string(closing) + ")");
}

// AU3d, AU.26: the order's walk bound counts only the time the bot could walk: the span of a fight, of a recovery and
// of a rest to full is not counted (the bot's one rest clock, noted each second while the executor may be held); a bot
// with neither ends at the bound it always had; a restart (NoteCloser, a count) restarts the acting count
void ActingWalk()
{
    QuestOrder order;
    order.word = QuestOrderWord::Field;
    order.minutes = 0.25f;
    order.walkMinutes = 0.5f;
    std::uint32_t const boundMs = X::MinutesMs(X::WALK_SLACK * order.walkMinutes + order.minutes);
    std::uint32_t const start = 0xFFFFFFFFu - 40000;  // wraps during the walk
    auto const fresh = [&order](std::uint32_t at)
    {
        QuestOrderRun run;
        run.order = order;
        run.startedAt = at;
        return run;
    };
    // one walking bot: the executor ticks each second while nothing holds it, the clock is noted each second
    struct Walk
    {
        QuestOrderRun run;
        TravelProgress::RestClock clock;
        std::uint32_t now;
        bool early{false};

        void Tick(std::uint32_t fightedMs = 0)
        {
            clock.Note(now, false);
            X::NoteActing(run, now, fightedMs, clock.PausedMs(now));
            early = early || X::End(run, now, false).has_value();
        }
        void Walks(int seconds)
        {
            for (int second = 0; second < seconds; ++second)
            {
                now += 1000;
                Tick();
            }
        }
        // the executor is held: no tick of its own until the walk goes on
        void Held(int seconds, bool resting)
        {
            for (int second = 0; second < seconds; ++second)
            {
                now += 1000;
                clock.Note(now, resting);
            }
        }
    };
    for (bool const fought : {true, false})
    {
        Walk walk{fresh(start), {}, start};
        QuestOrderRun twin = fresh(start);  // never told: today's wall clock
        walk.Walks(30);
        if (fought)
        {
            walk.Held(30, false);
            walk.Tick(30000);
        }
        walk.Held(180, true);
        walk.Walks(27);
        Check(!walk.early && walk.now - start > 200000 && walk.run.pausedMs >= 178000 &&
                  X::End(twin, walk.now, false) == QuestOrderEnd::Time,
              std::string("AU.26: a recovery of 180 s ") + (fought ? "after a fight" : "after a rise") +
                  " does not end the order time (wall clock would)");
        std::uint32_t const paused = walk.run.pausedMs;
        while (!X::End(walk.run, walk.now, false).has_value() && walk.now - start < 10 * boundMs)
            walk.Walks(1);
        std::uint32_t const acted = walk.now - start - walk.run.pausedMs;
        Check(walk.run.pausedMs == paused && acted >= boundMs && acted < boundMs + 2000,
              "AU.26: then the order ends time once the acting walk reaches the bound");
    }
    // a bot with no fight and no rest, however it stands: today's bound, to the millisecond
    QuestOrderRun idle = fresh(start);
    QuestOrderRun wall = fresh(start);
    std::uint32_t at = start;
    bool same = true;
    while (at - start < boundMs + 5000)
    {
        at += 500;
        X::NoteActing(idle, at, 0, 0);
        same = same && X::End(idle, at, false) == X::End(wall, at, false);
    }
    Check(same && idle.pausedMs == 0 && X::End(idle, start + boundMs, false) == QuestOrderEnd::Time &&
              !X::End(idle, start + boundMs - 1, false).has_value(),
          "AU.26: a bot that stalls with no rest ends at today's bound");
    // one continuous rest pauses the bound REST_PAUSE_MAX_MS at most: every order ends
    Walk sitter{fresh(start), {}, start};
    sitter.Walks(1);
    sitter.Held(600, true);
    sitter.now += 1000;
    X::NoteActing(sitter.run, sitter.now, 0, sitter.clock.PausedMs(sitter.now));
    Check(sitter.run.pausedMs == TravelProgress::REST_PAUSE_MAX_MS &&
              X::End(sitter.run, sitter.now, false) == QuestOrderEnd::Time,
          "AU.26: a rest that never ends pauses the bound REST_PAUSE_MAX_MS at most");
    // Pathing-2 PB16b: a trip of the order longer than the bound ends by its arrival, not `time`; the walk after a
    // trip that never arrived still ends `time`
    QuestOrderRun tripped = fresh(start);
    std::uint32_t on = start;
    X::NoteActing(tripped, on, 0, 0, true);
    bool cut = false;
    while (on - start < 3 * boundMs)
    {
        on += 5000;
        X::NoteActing(tripped, on, 0, 0, true);
        cut = cut || X::End(tripped, on, false).has_value();
    }
    QuestOrderRun arrived = tripped;
    arrived.arrivedAt = on;
    Check(!cut && X::End(arrived, on, false) != QuestOrderEnd::Time,
          "PB16b: a trip three times the bound long does not end time, and its arrival stands");
    std::uint32_t const after = on;
    while (!X::End(tripped, on, false).has_value() && on - after < 2 * boundMs)
    {
        on += 1000;
        X::NoteActing(tripped, on, 0, 0);
    }
    Check(X::End(tripped, on, false) == QuestOrderEnd::Time && on - after >= boundMs - 1000 &&
              on - after <= boundMs + 1000,
          "PB16b: the walk without a trip still ends time at the bound");
    // a restart restarts the acting count: the closer's pause stamp is the pause so far, a later fight extends it
    QuestOrderRun closer = fresh(start);
    at = start + 20000;
    X::NoteActing(closer, at, 0, 0);
    at += 40000;
    X::NoteActing(closer, at, 40000, 0);  // a fight of 40 s
    X::NoteCloser(closer, 100.0f, at);
    Check(closer.pausedAtCloser == closer.pausedMs && closer.pausedMs == 40000, "AU3d: NoteCloser stamps the pause");
    Check(!X::End(closer, at + boundMs - 1, false).has_value() &&
              X::End(closer, at + boundMs, false) == QuestOrderEnd::Time,
          "AU3d: a restart by NoteCloser restarts the bound on the acting clock");
    at += 30000;
    X::NoteActing(closer, at, 0, 30000);  // a rest of 30 s after the restart
    Check(!X::End(closer, at + boundMs - 30000, false).has_value() &&
              X::End(closer, at + boundMs, false) == QuestOrderEnd::Time,
          "AU.26: a rest after the restart extends it by its span");
    // after the arrival the stay stays on the wall clock
    QuestOrderRun there = fresh(start);
    X::NoteActing(there, start + 1000, 0, 0);
    there.arrivedAt = start + 2000;
    X::NoteActing(there, start + 1000 + 50000, 50000, 50000);
    Check(there.pausedMs == 0, "AU.26: no pause is counted after the arrival (the stay is on the wall clock)");
    // generated: the pause never exceeds the wall span, the end is never earlier than the wall clock's, every order
    // ends
    Gen gen{std::mt19937(0xA2600002u)};
    int bad = 0;
    for (int one = 0; one < 400; ++one)
    {
        std::uint32_t const began = static_cast<std::uint32_t>(gen.Int(0, 0x7FFFFFFF)) * 2u;
        Walk walk{fresh(began), {}, began};
        QuestOrderRun twin = fresh(began);
        for (int step = 0; step < 300 && !walk.early && !bad; ++step)
        {
            float const what = gen.Chance(0.3f) ? 1.0f : 0.0f;
            int const seconds = gen.Int(1, 90);
            if (what > 0.0f)
                walk.Held(seconds, true);
            else
                walk.Walks(seconds);
            bool const ends = X::End(walk.run, walk.now, false).has_value();
            bad += walk.run.pausedMs > walk.now - began || (ends && !X::End(twin, walk.now, false)) ? 1 : 0;
        }
        bad += walk.early ? 0 : 1;
    }
    Check(bad == 0,
          "AU.26: generated walks: the pause stays within the wall span, no end before the wall clock's, "
          "every order ends");
}

// WQ43 (L2): a ready quest the order would hand in leaves the log without its reward (the log upkeep or a player
// drops it): the log is counted again, so the quest is in no NoEnderQuests; a ready quest still held, or one handed
// in, counts nothing each tick
void HandInLeftLog()
{
    std::set<std::uint32_t> log = {871, 55};
    std::set<std::uint32_t> rewarded;
    QuestOrderRun run;
    run.order.expected = {{871, HAND_IN, 1}, {55, 0, 2}};
    auto const recount = [&log, &run]
    {
        run.open.clear();
        if (log.count(871))
            run.open.push_back({871, HAND_IN, 1});
        if (log.count(55))
            run.open.push_back({55, 0, 2});
    };
    recount();
    auto const worked = [&log](std::uint32_t quest) { return !log.count(quest); };  // complete or gone
    auto const gone = [&log, &rewarded](std::uint32_t quest) { return !log.count(quest) && !rewarded.count(quest); };
    Check(!X::CountAgain(run.open, worked, gone), "L2: a ready quest held and a quest worked count nothing each tick");
    log.erase(871);
    bool const counted = X::CountAgain(run.open, worked, gone);
    if (counted)
        recount();
    std::vector<std::uint32_t> const quests = X::NoEnderQuests(run);
    Check(counted && std::find(quests.begin(), quests.end(), 871u) == quests.end(),
          "L2: a quest gone from the log is in no NoEnderQuests (the log is counted again)");
    log.insert(871);
    recount();
    run.open[0].left = 0;  // handed in: NoteHandIns closed its need
    log.erase(871);
    rewarded.insert(871);
    Check(!X::CountAgain(run.open, worked, gone), "L2: a quest handed in counts nothing again");
    log.erase(55);
    Check(X::CountAgain(run.open, worked, gone), "L2: a worked quest that left the log counts again, as before");
}

void ShareAndAmounts()
{
    namespace F = Planner::QuestFailRows;
    using C = F::Credit;
    auto const share = [](std::vector<C> const& credits, bool complete)
    { return F::DoneShare(std::span<C const>(credits), complete); };
    Check(share({{3, 8}}, false) == 37 && share({{8, 8}, {0, 4}}, false) == 66 && share({{12, 8}, {0, 8}}, false) == 50,
          "share: credits done over credits required, each capped at its requirement, rounded down");
    Check(share({{8, 8}, {1, 1}}, true) == 100 && share({{0, 8}}, true) == 100 && share({}, true) == 0 &&
              share({}, false) == 0 && share({{0, 0}, {5, 0}}, false) == 0,
          "share: a complete quest with credits 100, a quest without any 0");
    Check(share({{7, 8}}, false) < 100 && share({{8, 8}}, false) == 100, "share: 100 only with every credit done");
    for (std::uint32_t const level : {0u, 1u, 12u, 83u})
        for (std::uint32_t const done : {0u, 1u, 50u, 99u, 100u})
        {
            std::int64_t const amount = F::AbandonAmount(level, done);
            Check(amount >= 1000 && amount / 1000 - 1 == done && amount % 1000 == level,
                  "abandon amount: share " + std::to_string(done) + " level " + std::to_string(level) + " reads back");
        }
    Check(F::AbandonAmount(12, std::nullopt) == 12 && F::AbandonAmount(83, std::nullopt) < 1000 &&
              F::AbandonAmount(12, 0) != F::AbandonAmount(12, std::nullopt) && F::AbandonAmount(12, 250) == 101012,
          "abandon amount: no share is the bare level (under 1000, as the old rows), a share over 100 counts 100");
    auto const signed10 = [](std::int64_t bits) { return bits >= 512 ? bits - 1024 : bits; };
    for (std::int32_t const x : {-91, 0, 5, 511, -512})
        for (std::uint32_t const minutes : {2u, 10u, 40u, 5000u})
        {
            std::uint64_t const cell = FieldCellKey(0, x, -x / 2);
            std::int64_t const amount = X::StallRowAmount(minutes, cell);
            bool const back = (amount & 0xFFF) == std::min<std::int64_t>(minutes, 0xFFF) &&
                              signed10((amount >> 12) & 0x3FF) == x && signed10((amount >> 22) & 0x3FF) == -x / 2;
            Check(amount >= 0 && back,
                  "stall amount: minutes " + std::to_string(minutes) + " cell " + std::to_string(x) + " reads back");
        }
}

// Questing-2 QS7a, field-sit: the quiet wait is sat out once SIT_AFTER_MS of it passed, once per quiet; the wait's own
// way out spends the quiet, a find starts a new one, a stand by something else lets it sit again SIT_AFTER_MS later;
// not before the arrival and not while it moves
// questing-4 QU18: giver 100 ends quest 1 (a hand-in the order expects), 200 ends quest 2 (expected as a take), 300
// ends nothing of the order
void ArrivalEndsEnderSkips()
{
    QuestOrder order;
    order.expected = {{.quest = 1, .objective = HAND_IN}, {.quest = 2, .objective = TAKE}};
    auto const isEnder = [](std::uint64_t giver, std::uint32_t quest) { return giver == 100 * quest; };
    Check(X::ExpectedEnder(order, std::uint64_t{100}, isEnder) &&
              !X::ExpectedEnder(order, std::uint64_t{200}, isEnder) &&
              !X::ExpectedEnder(order, std::uint64_t{300}, isEnder),
          "arrive: the ender of an expected hand-in, no other giver (QU18)");
    order.expected.erase(order.expected.begin());
    Check(!X::ExpectedEnder(order, std::uint64_t{100}, isEnder),
          "arrive: an order that expects no hand-in names no ender (mutant: a take's giver named)");
}

// Questing-2 QS25a (QS.23): a field order at a node arrives 150 yards from its point and its clocks start there; a
// target in sight is the aim, none the point, arrived or not; the bot sits and the order ends dry at the point; the
// walk's bound is the search's seconds
void ArrivalAndAim()
{
    using X::OrderStep;
    X::NodeView const view = X::ViewOf(nullptr);  // the reach without a dataset: 100 yards
    QuestOrder order;
    order.word = QuestOrderWord::Field;
    order.end = QuestOrderEnd::Done;
    order.mapId = MAP_A;
    order.node = NODE_A;
    order.minutes = 15.0f;
    QuestOrderRun fresh;
    fresh.order = order;
    fresh.arriveYards = X::ArriveYards(order, view, false);
    fresh.startedAt = 1000;
    Check(fresh.arriveYards == REACH + X::ARRIVE_BEYOND_REACH_YARDS && X::ArrivesNow(fresh, 150.0f) &&
              !X::ArrivesNow(fresh, 151.0f),
          "arrive: a field order at a node arrives 150 yards from its point (the reach plus 50), not at 151 (mutant: "
          "the arrival at the point)");
    QuestOrder const way = X::WayOrder(MAP_A, 0.0f, 0.0f, 12.5f, 30.0f);
    QuestOrder atNoNode = order;
    atNoNode.node = 0;
    QuestOrder handIn = order;
    handIn.word = QuestOrderWord::HandIn;
    QuestOrderRun unset;
    unset.order = order;
    Check(
        X::ArriveYards(order, view, true) == X::POINT_YARDS && X::ArriveYards(way, view, false) == X::POINT_YARDS &&
            X::ArriveYards(atNoNode, view, false) == X::POINT_YARDS &&
            X::ArriveYards(handIn, view, false) == X::POINT_YARDS && X::ArrivesNow(unset, 10.0f) &&
            !X::ArrivesNow(unset, 11.0f) && way.z == 12.5f,
        "arrive: an NPC aim, a way (its height the word's), an order at no node and a hand-in order arrive at the aim, "
        "10 yards, as before");

    QuestOrderRun run = fresh;
    std::uint32_t const arrived = 20000;
    run.arrivedAt = X::Stamp(arrived);
    QuestOrderRun working = run;
    working.lastFound = arrived + X::MinutesMs(order.minutes) - 1000;
    std::uint32_t const stayEnd = arrived + X::MinutesMs(order.minutes);
    Check(!X::End(run, arrived + X::LOOK_MS, false).has_value() && !X::End(run, stayEnd - 1, false).has_value() &&
              X::End(run, stayEnd, false) == QuestOrderEnd::Time && !X::End(working, stayEnd - 1, false).has_value() &&
              X::End(working, stayEnd, false) == QuestOrderEnd::Time,
          "arrive: the stay runs from the arrival at 150 yards; no dry end before the point or a find, and a point "
          "never reached ends at the stay (mutant: the dry clock from the arrival)");
    // QT10: the point reached 200 s after the arrival, longer than the dry time
    QuestOrderRun reached = run;
    std::uint32_t const atPoint = arrived + 200000;
    bool const walkingOn = !X::End(reached, atPoint, false).has_value();
    reached.pointAt = X::Stamp(atPoint);
    // a find since the arrival starts the clock short of the point; one from the way before it does not
    QuestOrderRun seen = run;
    seen.lastFound = arrived + 5000;
    QuestOrderRun stale = run;
    stale.lastFound = arrived - 5000;
    Check(walkingOn && !X::End(reached, atPoint + X::LOOK_MS - 1, false).has_value() &&
              X::End(reached, atPoint + X::LOOK_MS, false) == QuestOrderEnd::Dry &&
              !X::End(seen, arrived + 5000 + X::LOOK_MS - 1, false).has_value() &&
              X::End(seen, arrived + 5000 + X::LOOK_MS, false) == QuestOrderEnd::Dry &&
              !X::End(stale, arrived + 2 * X::LOOK_MS, false).has_value(),
          "dry clock: a walk to the point longer than the dry time does not end the order; with no target there it "
          "ends dry the dry time after the point, or after a target seen since the arrival");
    // a detour to an NPC and back: the point of the earlier visit does not start the clock of the new walk
    QuestOrderRun again = reached;
    X::NewAim(again);
    again.arrivedAt = atPoint + 2 * X::LOOK_MS;
    Check(!X::End(again, again.arrivedAt + X::LOOK_MS, false).has_value() && X::PointNow(again, 2.0f),
          "dry clock: a new aim forgets the point");

    Check(X::StepOf(true, 140.0f) == OrderStep::Target && X::StepOf(true, 5.0f) == OrderStep::Target &&
              X::StepOf(false, 140.0f) == OrderStep::ToAim && X::StepOf(false, 10.5f) == OrderStep::ToAim &&
              X::StepOf(false, X::POINT_YARDS) == OrderStep::Wait,
          "aim: a target in sight first, wherever the bot stands; none (none found, or one let go), the node's point, "
          "arrived or not; there the wait");
    QuestOrderRun npcRun = run;
    npcRun.aimNpc = true;
    QuestOrderRun walking = run;
    walking.arrivedAt = 0;
    QuestOrderRun noNode = run;
    noNode.order.node = 0;
    Check(X::PointNow(run, X::POINT_YARDS) && !X::PointNow(run, 11.0f) && !X::PointNow(npcRun, 5.0f) &&
              !X::PointNow(walking, 5.0f) && !X::PointNow(noNode, 5.0f),
          "point: an arrived field order at a node is at its point within 10 yards; not an NPC aim, an order before "
          "its arrival or one at no node");
    QuestOrderRun once = run;
    once.pointAt = X::Stamp(arrived + 1000);
    Check(!X::PointNow(once, 2.0f), "point: once per order");

    // A bot 200 yards off that finds nothing: 7 yards a second, a tick each half second
    constexpr float RUN_YARDS_PER_TICK = 3.5f;
    constexpr std::uint32_t TICK_MS = 500;
    QuestOrderRun trip = fresh;
    float yards = 200.0f;
    std::uint32_t now = 1000;
    std::optional<QuestOrderEnd> end;
    std::uint32_t satAt = 0;
    float satYards = -1.0f;
    for (int tick = 0; tick < 1000 && !end; ++tick, now += TICK_MS)
    {
        if (X::ArrivesNow(trip, yards))
            trip.arrivedAt = X::Stamp(now);
        if (X::PointNow(trip, yards))
            trip.pointAt = X::Stamp(now);
        end = X::End(trip, now, false);
        if (end)
            break;
        if (X::StepOf(false, yards) == OrderStep::ToAim)
            yards = std::max(0.0f, yards - RUN_YARDS_PER_TICK);
        else if (X::SitsDown(trip, true, now))
        {
            X::SatDown(trip, now);
            satAt = now;
            satYards = yards;
        }
    }
    Check(end == QuestOrderEnd::Dry && yards <= X::POINT_YARDS && now == trip.pointAt + X::LOOK_MS &&
              trip.pointAt > trip.arrivedAt,
          "trip: the dry end comes at the point, 60 s after the bot got there from 150 yards off");
    Check(trip.pointAt && satAt && satYards <= X::POINT_YARDS && satAt - trip.pointAt >= X::SIT_AFTER_MS &&
              satAt - trip.pointAt < X::SIT_AFTER_MS + TICK_MS,
          "trip: the bot sits only at the point, SIT_AFTER_MS after it got there (mutant: the quiet from the arrival)");

    // An order as NodeRoute builds it: the walk is its search's seconds
    constexpr float SEARCH_SECONDS = 270.0f;
    constexpr float STRAIGHT_MINUTES = 1.0f;
    QuestOrderRun route = fresh;
    route.order.walkMinutes = X::StartWalkMinutes(SEARCH_SECONDS / QuestFields::SECONDS_PER_MINUTE, STRAIGHT_MINUTES);
    std::uint32_t const boundMs =
        X::MinutesMs(X::WALK_SLACK * route.order.walkMinutes + route.order.minutes) + X::NpcSlackMs(route.order);
    Check(route.order.walkMinutes == 4.5f && X::StartWalkMinutes(0.0f, STRAIGHT_MINUTES) == STRAIGHT_MINUTES &&
              !X::End(route, route.startedAt + boundMs - 1, false).has_value() &&
              X::End(route, route.startedAt + boundMs, false) == QuestOrderEnd::Time,
          "walk: a route order keeps its search's minutes at the start (mutant: the straight walk), a test order "
          "without one walks straight; the bound is WALK_SLACK times that walk plus the stay");

    // O5: a way's target held at the arrival is the order's no longer unless the place takes it (ValidTarget asks
    // OnOrder each tick, its way clause before the arrival only); QT29: a field order keeps it, as any on its map
    QuestOrder wayHeld = order;
    wayHeld.allowanceYards = 30.0f;
    X::PickAsk const before{-160.0f, 0.0f, true};
    X::PickAsk const after{-140.0f, 0.0f, false};
    Check(X::OnOrder(way, view, before, FieldKind::Creature, 77, MAP_A, -150.0f, 5.0f) &&
              !X::OnOrder(way, view, after, FieldKind::Creature, 77, MAP_A, -150.0f, 5.0f) &&
              X::OnOrder(wayHeld, view, before, FieldKind::Creature, 77, MAP_A, -150.0f, 5.0f) &&
              X::OnOrder(wayHeld, view, after, FieldKind::Creature, 77, MAP_A, -150.0f, 5.0f),
          "held: a way's target on the way is taken before the arrival and passed over after it (O5); a field order "
          "keeps the one it took on the way");
}

void SitOut()
{
    QuestOrderRun run;
    Check(!X::SitsDown(run, true, 9000), "sit: not before the arrival");
    run.arrivedAt = 1000;
    Check(!X::SitsDown(run, true, 3000), "sit: not in the quiet's first seconds (a look may find the next target)");
    Check(!X::SitsDown(run, false, 7000), "sit: not while it moves, fights or rides");
    Check(X::SitsDown(run, true, 7000), "sit: still, SIT_AFTER_MS into the quiet");
    X::SatDown(run, 7000);
    Check(run.wait.sitting && !X::SitsDown(run, true, 8000), "sit: once, not again while seated");
    Check(X::StoodUp(run, 10000, false) == 3000 && !run.wait.sitting, "sit: the way out stands it up after 3 s");
    Check(!X::SitsDown(run, true, 40000), "sit: the quiet it stood up from is spent");
    run.lastFound = 41000;
    Check(!X::SitsDown(run, true, 44000) && X::SitsDown(run, true, 46000), "sit: a find starts a new quiet");
    X::SatDown(run, 46000);
    X::StoodUp(run, 47000, true);
    Check(!X::SitsDown(run, true, 50000) && X::SitsDown(run, true, 52000),
          "sit: stood by something else, again SIT_AFTER_MS later");
    Check(X::SIT_AFTER_MS < X::LOOK_MS, "sit: before the dry end");

    // Questing-coverage WQC17: a bot that waits at its order's place is on foot
    QuestOrderRun waits;
    Check(!X::KeepsOnFoot(waits, 9000), "on foot: not a run that never waited");
    waits.wait.waitedAt = X::Stamp(10000);
    Check(X::KeepsOnFoot(waits, 10000) && X::KeepsOnFoot(waits, 10000 + X::SIT_AFTER_MS - 1), "on foot: at the wait");
    Check(!X::KeepsOnFoot(waits, 10000 + X::SIT_AFTER_MS), "on foot: free again after it");

    // Questing-classic QC6: a bot at its work walks to an aim no ride is worth and rides to a farther one
    bool nearWalks = true;
    for (float const yards : {0.0f, 28.0f, 60.0f, 89.0f, X::RIDE_YARDS})
        nearWalks = nearWalks && X::WorksOnFoot(true, yards) && X::WorksOnFoot(false, yards);
    Check(nearWalks, "works on foot: every aim up to a ride's worth, at the place and on the way to it");
    Check(!X::WorksOnFoot(true, X::RIDE_YARDS + 1.0f) && !X::WorksOnFoot(false, 700.0f),
          "works on foot: a farther aim is ridden to, at the place too");
    Check(X::WorksOnFoot(true, std::nullopt), "works on foot: no aim yet at the place: the next target is not known");
    Check(!X::WorksOnFoot(false, std::nullopt), "works on foot: no aim and not at the place: free to ride");
}

// Planner PN44 (PN.50): the wait at places drawn among the sought entries' spawns, the sit at each and the move on
void WaitPlaces()
{
    std::vector<FieldSpawn> const spawns =
        Numbered({MakeSpawn(FieldKind::Creature, 257, MAP_A, 80.0f, 0.0f),    // 0-2: the sought workers at A
                  MakeSpawn(FieldKind::Creature, 257, MAP_A, 90.0f, 10.0f),   //
                  MakeSpawn(FieldKind::Creature, 257, MAP_A, 85.0f, -12.0f),  //
                  MakeSpawn(FieldKind::Creature, 300, MAP_A, 3.0f, 3.0f),     // 3: another entry at A's point
                  MakeSpawn(FieldKind::Creature, 257, MAP_A, 0.0f, 60.0f)});  // 4: a worker at B
    Members members;
    Hold(members, NODE_A, spawns, {0, 1, 2, 3});
    Hold(members, NODE_B, spawns, {4});
    NodeTargets const targets = Plant(spawns, members);
    X::NodeView const view = X::ViewOf(&targets);
    std::vector<Need> const needs = {MakeNeed(15, 0, NeedKind::Kill, {{FieldKind::Creature, 257, 1.0f}}, 7)};
    QuestOrderRun run;
    run.order = X::FieldOrder(view, needs, MAP_A, NODE_A, 0.0f, 0.0f, 0.0f, 5.0f);
    run.open = X::Open(needs);
    run.seeks = {{257, 0, false}};
    run.startedAt = 500;

    // the first place is drawn once arrived, at a field order's node only
    QuestOrderRun npcRun = run;
    npcRun.aimNpc = true;
    npcRun.arrivedAt = 1000;
    Check(!X::DrawsPlace(run) && !X::DrawsPlace(npcRun) && X::WaitYards(run) == X::POINT_YARDS,
          "wait place: none before the arrival nor at an NPC; the node's point is the wait's place until drawn");
    run.arrivedAt = 1000;
    Check(X::DrawsPlace(run), "wait place: drawn at the arrival");

    // the place lies a few yards off a sought spawn of the order's node: not at another entry's spawn at the node's
    // point (mutant: every member), not at the entry's spawn at another node (mutant: the entry anywhere)
    auto const inside = [](float value, float low, float high)
    { return value >= low - 0.01f && value <= high + 0.01f; };
    bool close = true;
    bool spread = true;
    std::set<std::uint32_t> drawnSpots;
    for (float const spotRoll : {0.0f, 0.3f, 0.5f, 0.8f, 1.0f})
        for (float const offsetRoll : {0.0f, 0.5f, 1.0f})
        {
            std::optional<X::WaitPlace> const place = X::DrawPlace(view, run, spotRoll, 0.25f, offsetRoll);
            if (!place)
            {
                close = false;
                continue;
            }
            drawnSpots.insert(place->spot);
            float const yards = X::NearestSpawnYards(view, run, place->at.x, place->at.y);
            close = close && place->spots == 3 && place->spawn.x >= 80.0f &&
                    inside(yards, X::PLACE_OFFSET_MIN_YARDS, X::PLACE_OFFSET_MAX_YARDS);
            spread = spread && inside(std::hypot(place->at.x - place->spawn.x, place->at.y - place->spawn.y),
                                      X::PLACE_OFFSET_MIN_YARDS, X::PLACE_OFFSET_MAX_YARDS);
        }
    Check(close && spread && drawnSpots.size() == 3,
          "wait place: a few yards off one of the three sought spawns of the node, each of them drawn by some roll");

    // AV5b: a spawn passed over, or inside a circle that shut a way, is drawn no more; none left, none drawn
    QuestOrderRun shutRun = run;
    shutRun.passedSpots = {{80.0f, 0.0f, 0.0f}};
    std::vector<BlockedWay::Spot> circles(1);
    circles[0] = {1, MAP_A, 90.0f, 10.0f, 0.0f, 3.0f, 10.0f, 0};
    std::set<std::uint32_t> open;
    for (float const spotRoll : {0.0f, 0.5f, 1.0f})
        open.insert(X::DrawPlace(view, shutRun, spotRoll, 0.0f, 0.0f, circles)->spot);
    shutRun.passedSpots.push_back({85.0f, -12.0f, 0.0f});
    Check(open == std::set<std::uint32_t>{3} && !X::DrawPlace(view, shutRun, 0.5f, 0.0f, 0.0f, circles) &&
              X::DrawPlace(view, shutRun, 0.5f, 0.0f, 0.0f)->spot == 2,
          "wait place: neither a passed spot nor one in a shut circle is drawn; none left, none");

    // AV5b: which blocked walk passes a field spot over: a drawn spot, or the node's point from within its arrive
    // distance; not the point from farther, a group's spot, or an order at NPCs
    constexpr std::uint32_t GROUP = 0xFFFFFFFF;
    QuestOrderRun spotRun = run;
    spotRun.arriveYards = 60.0f;
    bool const fromPoint = X::PassesSpot(spotRun, GROUP, 55.0f) && !X::PassesSpot(spotRun, GROUP, 70.0f);
    spotRun.waitSpot = 2;
    bool const drawnSpot = X::PassesSpot(spotRun, GROUP, 70.0f);
    spotRun.waitSpot = GROUP;
    bool const groups = X::PassesSpot(spotRun, GROUP, 5.0f);
    spotRun.waitSpot = 0;
    spotRun.aimNpc = true;
    Check(fromPoint && drawnSpot && !groups && !X::PassesSpot(spotRun, GROUP, 5.0f),
          "wait place: a blocked walk passes over a drawn spot or the point from within it, nothing else");

    // two bots draw different places, also round one spawn
    std::optional<X::WaitPlace> const one = X::DrawPlace(view, run, 0.1f, 0.2f, 0.3f);
    std::optional<X::WaitPlace> const two = X::DrawPlace(view, run, 0.7f, 0.6f, 0.9f);
    std::optional<X::WaitPlace> const sameSpawn = X::DrawPlace(view, run, 0.1f, 0.7f, 0.3f);
    Check(one && two && sameSpawn && one->spot != two->spot && sameSpawn->spot == one->spot &&
              std::hypot(one->at.x - two->at.x, one->at.y - two->at.y) > X::PLACE_YARDS &&
              std::hypot(one->at.x - sameSpawn->at.x, one->at.y - sameSpawn->at.y) > 1.0f,
          "wait place: two bots' rolls draw two places, also two at one spawn");

    // a target in sight comes before the wait wherever the bot stands; none, the walk to the place, the wait within
    // PLACE_YARDS of it
    X::TakePlace(run, one->spot, one->at.x, one->at.y, one->at.z);
    Check(!X::DrawsPlace(run) && X::WaitYards(run) == X::PLACE_YARDS &&
              X::StepOf(true, 2.0f, X::WaitYards(run)) == X::OrderStep::Target &&
              X::StepOf(true, 60.0f, X::WaitYards(run)) == X::OrderStep::Target &&
              X::StepOf(false, 9.0f, X::WaitYards(run)) == X::OrderStep::ToAim &&
              X::StepOf(false, X::PLACE_YARDS, X::WaitYards(run)) == X::OrderStep::Wait,
          "wait place: no wait with a target in sight; none, to the place and the wait there (mutant: the point's 10 "
          "yards)");

    // the first stand at the place is the point's (the dry clock, the empty look) and the place's
    std::uint32_t now = 20000;
    Check(!X::PointNow(run, 9.0f) && !X::PlaceNow(run, 9.0f) && X::PointNow(run, 3.0f) && X::PlaceNow(run, 3.0f),
          "wait place: stood at within PLACE_YARDS");
    run.pointAt = X::Stamp(now);
    run.placeAt = X::Stamp(now);
    Check(X::SeesEmpty(run, 3.0f, now, false) && !X::SeesEmpty(run, 9.0f, now, false),
          "wait place: the empty look is judged at the place, not 9 yards off it");

    // the sit at it lasts its drawn length, then the next place is drawn at another spawn
    Check(!X::SitsDown(run, true, now + X::SIT_AFTER_MS - 1) && X::SitsDown(run, true, now + X::SIT_AFTER_MS),
          "wait place: the sit SIT_AFTER_MS after the stand at the place");
    now += X::SIT_AFTER_MS;
    X::SatDown(run, now, X::SitLengthMs(run, 0.0f));
    QuestOrderRun quick = run;
    quick.quick = true;
    Check(run.sitMs == X::SIT_MIN_MS && X::SitLengthMs(run, 1.0f) == X::SIT_MAX_MS &&
              X::SitLengthMs(quick, 1.0f) == X::SIT_MAX_MS / X::QUICK_DIVISOR && X::SIT_MIN_MS >= 10 * 1000,
          "wait place: a sit lasts SIT_MIN_MS to SIT_MAX_MS, a quickorder's a quarter");
    Check(!X::MovesOn(run, now + run.sitMs - 1) && X::MovesOn(run, now + run.sitMs),
          "wait place: the sit's end moves on");
    std::uint32_t const quietBefore = X::QuietMs(run, now + run.sitMs);
    now += run.sitMs;
    X::StoodUp(run, now, false);
    bool other = true;
    for (float const spotRoll : {0.0f, 0.2f, 0.5f, 0.7f, 1.0f})
    {
        std::optional<X::WaitPlace> const next = X::DrawPlace(view, run, spotRoll, 0.5f, 0.5f);
        other = other && next && next->spot != run.waitSpot;
    }
    std::optional<X::WaitPlace> const next = X::DrawPlace(view, run, 0.5f, 0.5f, 0.5f);
    X::TakePlace(run, next->spot, next->at.x, next->at.y, next->at.z);
    Check(other && !run.placeAt && X::QuietMs(run, now) == quietBefore && !X::SitsDown(run, true, now + 60000),
          "wait place: the next place is another spawn's; moving keeps the dry clock and the bot sits only there");
    Check(X::PlaceNow(run, 2.0f) && !X::PointNow(run, 2.0f), "wait place: the next place is stood at, the point once");
    now += 10000;
    run.placeAt = X::Stamp(now);
    Check(!X::SitsDown(run, true, now + X::SIT_AFTER_MS - 1) && X::SitsDown(run, true, now + X::SIT_AFTER_MS),
          "wait place: a new place, a new sit (mutant: once per quiet)");

    // one spawn: the next place is round the same spawn; none of a sought entry: the node's point, no moves
    QuestOrderRun lone = run;
    lone.order.node = NODE_B;
    lone.waitSpot = 1;
    std::optional<X::WaitPlace> const round = X::DrawPlace(view, lone, 0.9f, 0.9f, 0.9f);
    QuestOrderRun none = run;
    none.seeks = {{999, 0, false}};
    QuestOrderRun noData = run;
    QuestOrderRun noPlace = run;
    X::TakePlace(noPlace, 0, 0.0f, 0.0f, 0.0f);
    X::SatDown(noPlace, now, X::SIT_MIN_MS);
    Check(round && round->spot == 1 && round->spots == 1 && !X::DrawPlace(view, none, 0.5f, 0.5f, 0.5f) &&
              !X::DrawPlace(NO_NODES, noData, 0.5f, 0.5f, 0.5f) &&
              X::NearestSpawnYards(view, none, 0.0f, 0.0f) < 0.0f && X::WaitYards(noPlace) == X::POINT_YARDS &&
              !X::MovesOn(noPlace, now + X::SIT_MAX_MS),
          "wait place: one spawn, round it again; no sought spawn or no dataset, the node's point and no move");

    // a new aim forgets the place
    QuestOrderRun aimed = run;
    X::NewAim(aimed);
    aimed.arrivedAt = now;
    Check(!aimed.waitSpot && !aimed.placeAt && X::DrawsPlace(aimed), "wait place: a new aim draws anew");
}

// Questing-2 QS25b (QS.25): the pick by worth per second, the walk at run speed and the kill's or use's seconds counted
void PickByWorth()
{
    QuestOrder order;
    order.mapId = MAP_A;
    order.cell = FieldCellKeyAt(MAP_A, order.x, order.y);
    X::PickAsk const ask{0.0f, 0.0f, false};
    std::vector<QuestOrderOpen> open = {{50, 0, 5}, {51, 0, 1}};
    auto const at = [](std::uint64_t guid, float x, std::uint32_t entry, float value, std::uint32_t need = 0)
    {
        return X::Candidate{need, FieldKind::Creature, guid, MAP_A, x, 0.0f, TargetJudgement::Unasked, 0, entry, value};
    };
    auto const pick = [&](std::vector<X::Candidate> const& candidates, X::PickAsk const& by)
    { return X::Pick(candidates, open, order, NO_NODES, by); };

    // one need, two kinds: one worth twice as much, 70 yards farther
    std::vector<X::Candidate> two = {at(1, 10.0f, 40, 1.0f), at(2, 80.0f, 41, 2.0f)};
    std::vector<X::Candidate> eaten = {at(1, 10.0f, 40, 1.0f), at(2, 95.0f, 41, 1.2f)};
    std::vector<X::Candidate> none = {at(1, 10.0f, 40, 0.0f), at(2, 80.0f, 41, 0.0f)};
    X::PickAsk slow = ask;
    slow.runSpeed = 1.0f;
    Check(
        pick(two, ask) == std::size_t{1} && pick(eaten, ask) == std::size_t{0} && pick(none, ask) == std::size_t{0} &&
            pick(two, slow) == std::size_t{0},
        "pick-worth: of two in sight the one worth more per second is picked though it is farther; the nearer when "
        "the walk eats the difference (or the bot walks slowly); worth nothing alike, the nearer (mutant: the nearest "
        "always)");

    // an object costs its use's seconds, fewer than a kill's: as far and worth as much, it goes first
    std::vector<X::Candidate> use = {at(1, 40.0f, 40, 1.0f), at(0, 40.0f, 42, 1.0f)};
    use[1].kind = FieldKind::Object;
    Check(pick(use, ask) == std::size_t{1}, "pick-worth: a kill's seconds and a use's are counted");

    // a talk's need (51) has no kill value: its creature is picked only when the order takes nothing worth something
    std::vector<X::Candidate> talk = {at(1, 5.0f, 60, 0.0f, 1), at(2, 90.0f, 41, 0.5f)};
    bool const valuedFirst = pick(talk, ask) == std::size_t{1};
    open[0].left = 0;
    bool const talkWhenAlone = pick(talk, ask) == std::size_t{0};
    open[0].left = 5;
    Check(valuedFirst && talkWhenAlone,
          "pick-worth: a target worth nothing (a talk's) is picked only when no target worth something is taken");

    // awareness is asked in the pick's order: the best left, the next by worth is asked and taken, the nearest (worth
    // nothing) never asked
    std::vector<X::Candidate> judged = {at(1, 90.0f, 40, 3.0f), at(2, 60.0f, 41, 1.5f), at(3, 5.0f, 43, 0.0f)};
    std::vector<std::uint64_t> asked;
    auto const judge = [&asked](X::Candidate const& candidate)
    {
        asked.push_back(candidate.guid);
        return candidate.guid == 1 ? TargetJudgement::Left : TargetJudgement::Take;
    };
    std::optional<std::size_t> const taken = X::PickJudged(judged, open, order, NO_NODES, ask, judge);
    Check(
        taken == std::size_t{1} && asked == std::vector<std::uint64_t>{1, 2},
        "pick-worth: awareness is asked by worth per second; the best left, the next is taken, the nearest not asked");

    // AV7c: one that can only be pulled out of its group waits until no other is taken; then the best of them is
    auto const pullsBut = [&](std::uint64_t taker)
    {
        std::vector<X::Candidate> group = {at(1, 90.0f, 40, 3.0f), at(2, 60.0f, 41, 1.5f), at(3, 5.0f, 43, 0.0f)};
        return X::PickJudged(group, open, order, NO_NODES, ask, [taker](X::Candidate const& candidate)
                             { return candidate.guid == taker ? TargetJudgement::Take : TargetJudgement::Pull; });
    };
    Check(pullsBut(3) == std::size_t{2} && pullsBut(0) == std::size_t{0},
          "pick-worth: a target to pull is picked only when no other is taken, the best one first");

    std::vector<std::uint32_t> const entries = {40, 41};
    Check(X::Lists(entries, 41) && !X::Lists(entries, 42) && !X::Lists(entries, 0),
          "pick-worth: a seek narrows to the picked kind only when its entries list it");

    // QS26: the kinds a seek searches, given its list (capped), the pick and an order's loot or chest objective
    auto const sought = [](std::vector<std::uint32_t> list, std::uint32_t only, bool orderSource)
    {
        X::Narrow(list, only, orderSource);
        return list;
    };
    using Kinds = std::vector<std::uint32_t>;
    Check(sought(entries, 42, true) == Kinds{42} && sought({}, 42, true) == Kinds{42},
          "pick-seek: on an order a loot or chest seek searches the pick, though the capped list lacks it");
    Check(sought(entries, 42, false) == entries && sought({}, 42, false).empty(),
          "pick-seek: any other seek keeps its list for a pick the list lacks");
    Check(sought(entries, 41, false) == Kinds{41} && sought(entries, 41, true) == Kinds{41},
          "pick-seek: a listed pick is searched alone");
    Check(sought(entries, 0, true) == entries && sought(entries, 0, false) == entries,
          "pick-seek: without a pick the list is searched");
}

// Questing-3 QT30 (QT.12, QT.19): a field order at its node whose look finds no target. EmptyTicks ticks it as DoOrder
// does (the first stand at the point, the end, the look every TICK_MS, the report) and then takes the plan of that
// second as the service does. Per second after the arrival: the bot's yards to the node's point, whether the look
// finds a target, whether awareness leaves the one it sees, whether the bot fights or loots, and the plan taken: none,
// one that begins with this order at so many priced minutes (kept), one that begins elsewhere (replaced)
struct EmptyScript
{
    std::function<float(std::uint32_t)> yards = [](std::uint32_t) { return 0.0f; };
    std::function<bool(std::uint32_t)> seen = [](std::uint32_t) { return false; };
    std::function<bool(std::uint32_t)> left = [](std::uint32_t) { return false; };
    std::function<bool(std::uint32_t)> busy = [](std::uint32_t) { return false; };
    std::function<std::optional<float>(std::uint32_t)> kept = [](std::uint32_t) { return std::optional<float>(); };
    std::function<bool(std::uint32_t)> replaced = [](std::uint32_t) { return false; };
};

// What the ticks did. sound, the step's invariant: a node is reported empty only by a look taken at its point that
// found nothing, the bot neither fighting nor looting and no candidate left by awareness in that quiet, and after the
// first report only once a target was found since; a dry end comes only at its bound (the wait's priced time, or the
// look time for a quiet no wait was paid for)
struct EmptyRun
{
    std::optional<QuestOrderEnd> end;
    std::uint32_t seconds{0};
    std::vector<std::uint32_t> reports;  // the seconds of the reports
    std::vector<std::uint32_t> waits;    // the seconds the paid waits began at
    bool sound{true};
};

QuestOrderRun EmptyOrder(float minutes)
{
    QuestOrderRun run;
    run.order.word = QuestOrderWord::Field;
    run.order.end = QuestOrderEnd::Done;
    run.order.mapId = MAP_A;
    run.order.node = NODE_A;
    run.order.cell = FieldCellKeyAt(MAP_A, 0.0f, 0.0f);
    run.order.minutes = minutes;
    run.order.expected = {{102, 0, 8}};
    run.open = {{102, 0, 8}};
    run.seeks = {{98, 0, false}};
    return run;
}

EmptyRun EmptyTicks(QuestOrderRun& run, EmptyScript const& script, std::uint32_t limitSeconds, std::uint32_t base)
{
    EmptyRun out;
    run.startedAt = X::Stamp(base);
    run.arrivedAt = X::Stamp(base);
    bool foundSince = true;  // a find since the report before; the first report needs none
    for (std::uint32_t s = 0; s <= limitSeconds; s += TICK_MS / 1000)
    {
        std::uint32_t const now = base + s * 1000;
        float const yards = script.yards(s);
        if (X::PointNow(run, yards))
            run.pointAt = X::Stamp(now);
        if (std::optional<QuestOrderEnd> const end = X::End(run, now, false))
        {
            if (*end == QuestOrderEnd::Dry)
                out.sound = out.sound && (X::PaidWait(run) ? now - run.wait.paidSince >= run.wait.paidMs ||
                                                                 now - run.arrivedAt >= X::MinutesMs(run.order.minutes)
                                                           : X::QuietMs(run, now) >= X::LOOK_MS);
            out.end = end;
            out.seconds = s;
            return out;
        }
        bool const left = script.left(s);
        if (left)
            X::NoteJudged(run, TargetJudgement::Left, now);
        if (script.seen(s))
        {
            run.lastFound = X::Stamp(now);
            foundSince = true;
        }
        else if (X::SeesEmpty(run, yards, now, script.busy(s)))
        {
            out.sound = out.sound && foundSince && !left && !script.busy(s) && yards <= X::POINT_YARDS;
            foundSince = false;
            X::ReportEmpty(run, now);
            out.reports.push_back(s);
        }
        if (script.replaced(s))
            run.replaced = true;
        else if (std::optional<float> const minutes = script.kept(s); minutes && X::BeginPaidWait(run, now, *minutes))
            out.waits.push_back(s);
    }
    out.seconds = limitSeconds;
    return out;
}

std::string Seconds(std::vector<std::uint32_t> const& seconds)
{
    std::string text;
    for (std::uint32_t const s : seconds)
        text += (text.empty() ? "" : ",") + std::to_string(s);
    return "[" + text + "]";
}

void SeenEmpty(std::uint32_t seed)
{
    using Reports = std::vector<std::uint32_t>;
    constexpr std::uint32_t LOOK_S = X::LOOK_MS / 1000;
    auto const at = [](std::uint32_t second) { return [second](std::uint32_t s) { return s == second; }; };
    auto const keptAt = [](std::uint32_t second, float minutes)
    { return [=](std::uint32_t s) { return s == second ? std::optional<float>(minutes) : std::nullopt; }; };
    auto const told = [](EmptyRun const& ran)
    {
        return Name(ran.end) + " at " + std::to_string(ran.seconds) + " s, reports " + Seconds(ran.reports) +
               ", waits " + Seconds(ran.waits) + (ran.sound ? "" : ", UNSOUND");
    };
    // the clock early, past half its range (a stamp of 0 is "not yet", not "long ago") and across its wrap
    for (std::uint32_t const base : {5000u, 0x90000000u, 0xFFFFFFFFu - 30000u})
    {
        std::string const clock = " [clock " + std::to_string(base) + "]";
        {
            // arrived 150 yd out, at the point 10 s later: the first look there reports, once, and with no plan taken
            // the look time bounds the order as before
            QuestOrderRun run = EmptyOrder(10.0f);
            EmptyScript script;
            script.yards = [](std::uint32_t s) { return s < 10 ? 120.0f : 0.0f; };
            EmptyRun const ran = EmptyTicks(run, script, 600, base);
            Check(
                ran.reports == Reports{10} && ran.end == QuestOrderEnd::Dry && ran.seconds == 10 + LOOK_S && ran.sound,
                "empty: the first empty look at the node's point reports, once; no plan taken: dry the look time "
                "after the point (" +
                    told(ran) + ")" + clock);
        }
        {
            // a target found at 20 s ends the emptiness: the next empty look reports again
            QuestOrderRun run = EmptyOrder(10.0f);
            EmptyScript script;
            script.seen = at(20);
            EmptyRun const ran = EmptyTicks(run, script, 600, base);
            Check(ran.reports == Reports{0, 22} && ran.end == QuestOrderEnd::Dry && ran.seconds == 20 + LOOK_S &&
                      ran.sound,
                  "empty: once per emptiness, again only after a target was found (" + told(ran) + ")" + clock);
        }
        {
            // not empty for another reason: fighting or looting; an order that seeks nothing, at no node, aimed at an
            // NPC; a point never reached; a candidate awareness leaves
            QuestOrderRun busy = EmptyOrder(10.0f);
            EmptyScript busyScript;
            busyScript.busy = [](std::uint32_t s) { return s < 30; };
            EmptyRun const busyRan = EmptyTicks(busy, busyScript, 600, base);
            QuestOrderRun explore = EmptyOrder(10.0f);
            explore.seeks.clear();
            QuestOrderRun nowhere = EmptyOrder(10.0f);
            nowhere.order.node = 0;
            QuestOrderRun npc = EmptyOrder(10.0f);
            npc.aimNpc = true;
            QuestOrderRun far = EmptyOrder(10.0f);
            EmptyScript farScript;
            farScript.yards = [](std::uint32_t) { return 40.0f; };
            std::array<EmptyRun, 3> const never = {EmptyTicks(explore, {}, 600, base),
                                                   EmptyTicks(nowhere, {}, 600, base), EmptyTicks(npc, {}, 600, base)};
            EmptyRun const farRan = EmptyTicks(far, farScript, 600, base);
            bool const none = std::all_of(never.begin(), never.end(),
                                          [](EmptyRun const& ran)
                                          {
                                              return ran.reports.empty() && ran.end == QuestOrderEnd::Dry &&
                                                     ran.seconds == LOOK_S && ran.sound;
                                          }) &&
                              farRan.reports.empty() && farRan.end == QuestOrderEnd::Time && farRan.seconds == 600;
            Check(busyRan.reports == Reports{30} && busyRan.sound && none,
                  "empty: no report while the bot fights or loots, nor from an order that seeks nothing, is at no "
                  "node or aims at an NPC (the look time bounds those) or never stood at the point (the stay does) "
                  "(busy: " +
                      told(busyRan) + ")" + clock);
            QuestOrderRun danger = EmptyOrder(10.0f);
            EmptyScript dangerScript;
            dangerScript.left = [](std::uint32_t) { return true; };
            EmptyRun const dangerRan = EmptyTicks(danger, dangerScript, 600, base);
            QuestOrderRun leftOnce = EmptyOrder(10.0f);
            EmptyScript onceScript;
            onceScript.left = at(0);
            onceScript.seen = at(10);
            EmptyRun const onceRan = EmptyTicks(leftOnce, onceScript, 600, base);
            Check(dangerRan.reports.empty() && dangerRan.end == QuestOrderEnd::Danger && dangerRan.seconds == LOOK_S &&
                      onceRan.reports == Reports{12} && onceRan.sound,
                  "empty: a place whose candidates awareness leaves is not empty and ends danger as before; one left "
                  "before a find does not count in the quiet after it (" +
                      told(dangerRan) + "; " + told(onceRan) + ")" + clock);
        }
        {
            // the plan taken after the report keeps the order: a paid wait of its priced time, longer or shorter than
            // the look time, which ends dry; a later plan with the same first stop does not start it anew
            QuestOrderRun longer = EmptyOrder(10.0f);
            EmptyScript longScript;
            longScript.kept = [](std::uint32_t s)
            { return s == 4 || s == 30 ? std::optional<float>(s == 4 ? 2.0f : 3.0f) : std::nullopt; };
            EmptyRun const longRan = EmptyTicks(longer, longScript, 600, base);
            QuestOrderRun shorter = EmptyOrder(10.0f);
            EmptyScript shortScript;
            shortScript.kept = keptAt(4, 0.25f);
            EmptyRun const shortRan = EmptyTicks(shorter, shortScript, 600, base);
            Check(longRan.waits == Reports{4} && longRan.end == QuestOrderEnd::Dry && longRan.seconds == 4 + 120 &&
                      longRan.reports == Reports{0} && longRan.sound && shortRan.waits == Reports{4} &&
                      shortRan.end == QuestOrderEnd::Dry && shortRan.seconds == 20 && shortRan.sound,
                  "paid wait: the order kept by the report's plan ends dry when its priced time passed, 2 min or 15 "
                  "s, not at the look time, and a later plan does not restart it (" +
                      told(longRan) + "; " + told(shortRan) + ")" + clock);
            QuestOrderRun unpriced = EmptyOrder(10.0f);
            EmptyScript unpricedScript;
            unpricedScript.kept = keptAt(4, 0.0f);
            EmptyRun const unpricedRan = EmptyTicks(unpriced, unpricedScript, 600, base);
            QuestOrderRun full = EmptyOrder(10.0f);  // a plan that keeps an order which reported nothing
            EmptyScript fullScript;
            fullScript.yards = [](std::uint32_t) { return 40.0f; };
            fullScript.kept = keptAt(4, 2.0f);
            EmptyRun const fullRan = EmptyTicks(full, fullScript, 600, base);
            Check(unpricedRan.waits.empty() && unpricedRan.seconds == LOOK_S && fullRan.waits.empty() &&
                      fullRan.end == QuestOrderEnd::Time && fullRan.seconds == 600,
                  "paid wait: none for an unpriced stay (the look time bounds it) or an order that reported nothing, "
                  "its point never reached (the stay does) (" +
                      told(unpricedRan) + "; " + told(fullRan) + ")" + clock);
        }
        {
            // a target appearing ends the wait: the order works on by the ordinary rule; the next emptiness is
            // reported and may be paid for again
            QuestOrderRun run = EmptyOrder(10.0f);
            EmptyScript script;
            script.kept = keptAt(4, 2.0f);
            script.seen = at(30);
            EmptyRun const ran = EmptyTicks(run, script, 600, base);
            QuestOrderRun twice = EmptyOrder(10.0f);
            EmptyScript twiceScript = script;
            twiceScript.kept = [](std::uint32_t s)
            { return s == 4 || s == 34 ? std::optional<float>(s == 4 ? 2.0f : 1.0f) : std::nullopt; };
            EmptyRun const twiceRan = EmptyTicks(twice, twiceScript, 600, base);
            Check(ran.reports == Reports{0, 32} && ran.waits == Reports{4} && ran.end == QuestOrderEnd::Dry &&
                      ran.seconds == 30 + LOOK_S && ran.sound && twiceRan.waits == Reports{4, 34} &&
                      twiceRan.end == QuestOrderEnd::Dry && twiceRan.seconds == 34 + 60 && twiceRan.sound,
                  "paid wait: a target appearing ends it, and the next emptiness is reported and paid for anew (" +
                      told(ran) + "; " + told(twiceRan) + ")" + clock);
        }
        {
            // the report's plan begins elsewhere: replaced at the next tick; the stay's end ends a wait that holds as
            // its priced time would (dry), also one priced at the whole stay (live: 300 s, the plan 5 s after the
            // arrival), and a stay that ends after a find ends `time`; a candidate left during the wait names its end
            // danger
            QuestOrderRun other = EmptyOrder(10.0f);
            EmptyScript otherScript;
            otherScript.replaced = at(4);
            EmptyRun const otherRan = EmptyTicks(other, otherScript, 600, base);
            QuestOrderRun late = EmptyOrder(1.5f);
            EmptyScript lateScript;
            lateScript.kept = keptAt(4, 2.0f);
            EmptyRun const lateRan = EmptyTicks(late, lateScript, 600, base);
            QuestOrderRun whole = EmptyOrder(5.0f);
            EmptyScript wholeScript;
            wholeScript.kept = keptAt(4, 5.0f);
            EmptyRun const wholeRan = EmptyTicks(whole, wholeScript, 600, base);
            QuestOrderRun found = EmptyOrder(1.5f);
            EmptyScript foundScript;
            foundScript.kept = keptAt(4, 2.0f);
            foundScript.seen = at(40);
            EmptyRun const foundRan = EmptyTicks(found, foundScript, 600, base);
            QuestOrderRun risky = EmptyOrder(10.0f);
            EmptyScript riskyScript;
            riskyScript.kept = keptAt(4, 2.0f);
            riskyScript.left = at(50);
            EmptyRun const riskyRan = EmptyTicks(risky, riskyScript, 600, base);
            Check(otherRan.end == QuestOrderEnd::Replaced && otherRan.seconds == 6 &&
                      lateRan.end == QuestOrderEnd::Dry && lateRan.seconds == 90 && lateRan.sound &&
                      wholeRan.waits == Reports{4} && wholeRan.end == QuestOrderEnd::Dry && wholeRan.seconds == 300 &&
                      wholeRan.sound && foundRan.end == QuestOrderEnd::Time && foundRan.seconds == 90 &&
                      riskyRan.end == QuestOrderEnd::Danger && riskyRan.seconds == 4 + 120,
                  "paid wait: a plan that begins elsewhere ends the order replaced, the stay's time ends a wait paid "
                  "for late or for the whole stay dry and one that found a target `time`, a candidate awareness left "
                  "names the wait's end danger (" +
                      told(otherRan) + "; " + told(lateRan) + "; " + told(wholeRan) + "; " + told(foundRan) + "; " +
                      told(riskyRan) + ")" + clock);
        }
    }

    // Generated: any mix of walks to the point, finds, fights, left candidates and plans. Every order ends within its
    // stay, every report is sound, and a point never reached reports nothing
    std::mt19937 rng(seed ^ 0x7F4A7C15u);
    constexpr int ORDERS = 500;
    int unsound = 0;
    int unended = 0;
    int strayReports = 0;
    int reported = 0;
    int waited = 0;
    std::map<std::string, int> ends;
    for (int i = 0; i < ORDERS; ++i)
    {
        auto const chance = [&rng](std::uint32_t percent) { return rng() % 100 < percent; };
        constexpr std::uint32_t NEVER = 0xFFFFFFFFu;
        float const minutes = 1.0f + static_cast<float>(rng() % 11) * 0.5f;
        std::uint32_t const limit = static_cast<std::uint32_t>(minutes * 60.0f);
        std::uint32_t const pointAt = chance(10) ? NEVER : rng() % 40;
        std::uint32_t const seenPercent = std::array<std::uint32_t, 4>{0, 0, 3, 15}[rng() % 4];
        std::uint32_t const busyPercent = chance(30) ? 20 : 0;
        std::uint32_t const leftPercent = chance(15) ? 10 : 0;
        std::uint32_t const planPercent = std::array<std::uint32_t, 3>{0, 5, 30}[rng() % 3];
        std::vector<std::uint8_t> seen, busy, left, replaced;
        std::vector<std::optional<float>> kept;
        for (std::uint32_t s = 0; s <= limit + 10; ++s)
        {
            seen.push_back(chance(seenPercent));
            busy.push_back(chance(busyPercent));
            left.push_back(chance(leftPercent));
            bool const plan = chance(planPercent);
            bool const elsewhere = plan && chance(25);
            replaced.push_back(elsewhere);
            kept.push_back(plan && !elsewhere ? std::optional<float>(static_cast<float>(rng() % 13) * 0.5f)
                                              : std::nullopt);
        }
        EmptyScript script;
        script.yards = [pointAt](std::uint32_t s) { return pointAt == NEVER || s < pointAt ? 60.0f : 0.0f; };
        script.seen = [&seen](std::uint32_t s) { return seen[s] != 0; };
        script.busy = [&busy](std::uint32_t s) { return busy[s] != 0; };
        script.left = [&left](std::uint32_t s) { return left[s] != 0; };
        script.replaced = [&replaced](std::uint32_t s) { return replaced[s] != 0; };
        script.kept = [&kept](std::uint32_t s) { return kept[s]; };
        std::uint32_t const base = std::array<std::uint32_t, 3>{5000u, 0x90000000u, 0xFFFFFFFFu - 30000u}[rng() % 3];
        QuestOrderRun run = EmptyOrder(minutes);
        EmptyRun const ran = EmptyTicks(run, script, limit + 10, base);
        unsound += ran.sound ? 0 : 1;
        unended += ran.end && ran.seconds <= limit + TICK_MS / 1000 ? 0 : 1;
        strayReports += pointAt == NEVER && !ran.reports.empty() ? 1 : 0;
        reported += ran.reports.empty() ? 0 : 1;
        waited += ran.waits.empty() ? 0 : 1;
        ++ends[Name(ran.end)];
    }
    std::string endText;
    for (auto const& [name, count] : ends)
        endText += " " + name + ":" + std::to_string(count);
    Check(unsound == 0 && unended == 0 && strayReports == 0 && reported > ORDERS / 4 && waited > ORDERS / 20 &&
              ends["dry"] > 0 && ends["time"] > 0 && ends["replaced"] > 0,
          "empty, " + std::to_string(ORDERS) +
              " generated orders: every report is by a look at the point that found "
              "nothing for no other reason, every wait ends (" +
              std::to_string(unsound) + " unsound, " + std::to_string(unended) + " unended, " +
              std::to_string(strayReports) + " reports off the point; " + std::to_string(reported) + " reported, " +
              std::to_string(waited) + " waited; ends" + endText + ")");
}

// Questing-3 QT32 (QT.20): an arrived field order with an open explore need whose trigger lies within its point's
// reach enters that trigger, and every order still ends. The broken link: an explore need has no source, so the order
// seeks nothing for it (CountOrder) and no look finds it; the order sat at its point and ended dry, its need unworked
struct TriggerRun
{
    std::optional<QuestOrderEnd> end;
    std::uint32_t seconds{0};
    std::uint32_t worked{0};  // ticks on the trigger's walk
};

// The executor's order of a tick (DoOrder): the end first, then the trigger when nothing else is found. The trigger
// credits at creditAt, or (NEVER) gives nothing: its message's hold ends at closeAt (ExploreAct::Tried, CloseNeed)
TriggerRun TriggerTicks(QuestOrderRun& run, std::span<X::TriggerSpot const> spots, int creditAt, int closeAt)
{
    constexpr std::uint32_t BASE = 5000;
    constexpr std::uint32_t LIMIT_S = 1200;
    TriggerRun out;
    run.startedAt = X::Stamp(BASE);
    run.arrivedAt = X::Stamp(BASE);
    std::size_t worked = run.open.size();
    for (std::uint32_t s = 0; s <= LIMIT_S; s += TICK_MS / 1000)
    {
        std::uint32_t const now = BASE + s * 1000;
        if (X::PointNow(run, 0.0f))
            run.pointAt = X::Stamp(now);
        if (creditAt != NEVER && s == static_cast<std::uint32_t>(creditAt) && worked < run.open.size())
        {
            run.open[worked].left = 0;  // the recount after the credit (CountOrder)
            run.lastFound = X::Stamp(now);
        }
        if (closeAt != NEVER && s == static_cast<std::uint32_t>(closeAt) && worked < run.open.size())
            X::CloseNeed(run.open, worked);
        if (std::optional<QuestOrderEnd> const end = X::End(run, now, false))
        {
            out.end = end;
            out.seconds = s;
            return out;
        }
        std::optional<std::size_t> const at = X::PickTrigger(spots, run, REACH, worked, 0.0f, 0.0f);
        worked = at ? spots[*at].need : run.open.size();
        if (at)
        {
            run.lastFound = X::Stamp(now);
            ++out.worked;
        }
    }
    out.seconds = LIMIT_S;
    return out;
}

void ExploreTriggers()
{
    QuestOrderRun base;
    base.order.word = QuestOrderWord::Field;
    base.order.end = QuestOrderEnd::Done;
    base.order.mapId = MAP_A;
    base.order.node = NODE_A;
    base.order.minutes = 10.0f;
    base.order.expected = {{60, 0, 1}};
    base.open = {{60, 0, 1}, {61, 0, 1}, {62, 0, 1}, {63, 0, 4}};
    // 60 beside the point, 61 nearer the bot (40 yd west), 62 past the reach, 63 a kill (no trigger); one on map B
    std::vector<X::TriggerSpot> const spots = {{0, FIRST_TRIGGER, MAP_A, 9.8f, 0.0f},
                                               {1, FIRST_TRIGGER + 1, MAP_A, -30.0f, 0.0f},
                                               {2, FIRST_TRIGGER + 2, MAP_A, REACH + 5.0f, 0.0f},
                                               {3, FIRST_TRIGGER + 3, MAP_B, 0.0f, 0.0f}};
    std::size_t const none = base.open.size();
    QuestOrderRun run = base;
    Check(base.seeks.empty() && !X::PickTrigger(spots, run, REACH, none, -40.0f, 0.0f),
          "explore: the order seeks nothing for its explore needs, and walks into no trigger before its arrival");
    run.arrivedAt = X::Stamp(5000);
    Check(X::PickTrigger(spots, run, REACH, none, -40.0f, 0.0f) == std::size_t{1} &&
              X::PickTrigger(spots, run, REACH, 0, -40.0f, 0.0f) == std::size_t{0},
          "explore: arrived, the order walks into the trigger of an open explore need within its point's reach, the "
          "nearest to the bot; the one it works stays picked");
    QuestOrderRun closed = run;
    X::CloseNeed(closed.open, 1);
    closed.open[0].left = 0;
    Check(!X::PickTrigger(spots, closed, REACH, none, -40.0f, 0.0f) && X::StandClosed(closed.open[1].refusals),
          "explore: a closed need and a credited one are walked into no more; a trigger past the reach or on another "
          "map is none");
    QuestOrderRun way = run;
    way.order.word = QuestOrderWord::Way;
    Check(!X::PickTrigger(spots, way, REACH, none, 0.0f, 0.0f), "explore: a way walks into no trigger");

    std::vector<X::TriggerSpot> const one = {spots[0]};
    QuestOrderRun lone = base;
    lone.open = {{60, 0, 1}};
    QuestOrderRun credited = lone;
    TriggerRun const done = TriggerTicks(credited, one, 20, NEVER);
    QuestOrderRun broken = lone;
    TriggerRun const tried = TriggerTicks(broken, one, NEVER, 30);
    Check(done.end == QuestOrderEnd::Done && done.seconds == 20 && done.worked == 10,
          "explore: the order works the trigger until the credit and ends done (" + std::to_string(done.worked) +
              " ticks, " + Name(done.end) + " at " + std::to_string(done.seconds) + " s)");
    Check(tried.end == QuestOrderEnd::Dry && tried.seconds == 28 + X::LOOK_MS / 1000,
          "explore: a trigger that gives nothing closes its need, and the order ends dry the look time after its last "
          "walk (" +
              Name(tried.end) + " at " + std::to_string(tried.seconds) + " s)");
}

// A need that cannot be done (a use without its item) closes alone: the order goes on with its other needs, its quest
// is given up once, and only with every need closed does the order end, dry
void ClosedNeeds()
{
    QuestOrderRun run;
    run.order.word = QuestOrderWord::Field;
    run.order.end = QuestOrderEnd::Done;
    run.order.mapId = MAP_A;
    run.order.x = 50.0f;
    run.order.y = 50.0f;
    run.order.cell = FieldCellKeyAt(MAP_A, run.order.x, run.order.y);
    run.order.minutes = 10.0f;
    run.order.expected = {{70, 0, 2}, {71, 0, 1}, {71, 1, 1}};
    run.open = {{70, 0, 2}, {71, 0, 1}, {71, 1, 1}};
    run.startedAt = X::Stamp(1000);
    run.arrivedAt = X::Stamp(1000);
    std::uint32_t const found = 1000 + X::LOOK_MS / 2;
    run.lastFound = X::Stamp(found);
    X::PickAsk ask;
    ask.x = run.order.x;
    ask.y = run.order.y;
    // The use target (need 1) beside the bot, a kill (need 0) farther off, quest 71's other need farthest
    std::vector<X::Candidate> const seen = {{1, FieldKind::Object, 0, MAP_A, 51.0f, 50.0f},
                                            {0, FieldKind::Creature, 0, MAP_A, 60.0f, 50.0f},
                                            {2, FieldKind::Object, 0, MAP_A, 70.0f, 50.0f}};
    auto const pick = [&run, &seen, &ask] { return X::Pick(seen, run.open, run.order, NO_NODES, ask); };
    Check(pick() == std::size_t{0}, "closed: with every need open the look takes the use beside the bot");
    Check(X::CloseNeed(run.open, 1), "closed: the first closed need of a quest gives the quest up");
    Check(pick() == std::size_t{1} && !X::End(run, found + X::LOOK_MS / 2, false),
          "closed: the order goes on with the kill beside the closed use");
    Check(!X::CloseNeed(run.open, 2), "closed: the quest's second closed need writes no second failure row");
    Check(pick() == std::size_t{1} && !X::CloseNeed(run.open, run.open.size()),
          "closed: a need that is none closes none");
    Check(X::CloseNeed(run.open, 0) && !pick(), "closed: with every need closed the look takes nothing");
    Check(X::End(run, found + X::LOOK_MS, false) == QuestOrderEnd::Dry,
          "closed: and the order ends dry the look time after its last find");

    // PQ17: one need is given up once, however often it closes, also after a recount that brought a credit
    std::vector<Planner::QuestOrderOpen> twice = {{71, 0, 3}, {71, 1, 2}};
    Check(X::CloseNeed(twice, 0) && !X::CloseNeed(twice, 0), "once: a need closed twice answers true once");
    std::vector<Planner::QuestOrderOpen> recounted = {{71, 0, 2}, {71, 1, 2}};
    X::CarryRefusals(twice, recounted);
    Check(!X::CloseNeed(recounted, 0), "once: a recounted need stays given up");
    Check(!X::CloseNeed(recounted, 1), "once: nor does the quest's other need give it up again");
    std::vector<Planner::QuestOrderOpen> stood = {{72, 0, 1}};
    stood[0].refusals = X::STAND_REFUSALS;
    Check(X::CloseNeed(stood, 0), "once: a no_stand close still writes its row");

    ChainUse use;
    use.Engaged(71, 0, 500);
    Check(!use.Of(71, 0), "chain: an engagement before any use starts no wait");
    use = {71, 0, 1000};
    use.Engaged(70, 0, 2000);
    use.Engaged(71, 1, 2000);
    Check(use.Of(71, 0) && use.at == 1000 && !use.Of(70, 0) && !use.Of(71, 1),
          "chain: another need's work neither has the wait nor prolongs it");
    use.Engaged(71, 0, 3000);
    Check(use.at == 3000, "chain: the work on what the use brought forth prolongs it");
}

// Planner PN48 (PN.56): the follower of a held trip yields its tick to the order's executor while the do-quest status
// holds the trip with an order and the bot is on foot on a walk leg: for a due look (the trip's clocks go on) and for
// a held target (the trip aside) its engage reaches without the trip; else, and on a flight, a vessel's leg, another
// holder's trip or without an order, it steps the trip
void TripYields()
{
    using X::TripYield;
    std::uint32_t const quest = StatusEnd::STATUS_DO_QUEST;
    Check(X::LookDue(0, 0) && !X::LookDue(5, X::SCAN_MS - 1) && X::LookDue(5, X::SCAN_MS),
          "trip yield: the look is due with no look yet (a target let go) or SCAN_MS after the last (mutant: the "
          "stamp's zero read as a look just now)");
    Check(X::YieldOf(quest, true, true, true, true, false, false) == TripYield::Look &&
              X::YieldOf(quest, true, true, true, false, false, false) == TripYield::Step,
          "trip yield: on foot on a walk with an order, a due look yields and a look not due steps the trip "
          "(mutant: the look's clock ignored)");
    Check(X::YieldOf(quest, true, true, true, false, true, false) == TripYield::Target &&
              X::YieldOf(quest, true, true, true, true, true, false) == TripYield::Target,
          "trip yield: a held target yields with the trip aside, the look due or not (mutant: the hold read only "
          "when a look is due)");
    Check(X::YieldOf(quest, true, true, true, false, true, true) == TripYield::Step &&
              X::YieldOf(quest, true, true, true, true, true, true) == TripYield::Step,
          "trip yield (PN48 fix): a held target whose approach waits on the trip steps the trip, the look due or not "
          "(mutant: the hold yields always, and neither the trip nor the approach moves)");
    Check(X::OwnsGiveUp(false, false, false) && X::OwnsGiveUp(false, false, true) && X::OwnsGiveUp(true, true, true),
          "give-up (AX40): the order takes it with no trip, and at its held target while the trip stands aside "
          "(mutant: only without a trip, and nobody takes it)");
    Check(!X::OwnsGiveUp(true, false, true) && !X::OwnsGiveUp(true, false, false) && !X::OwnsGiveUp(true, true, false),
          "give-up (AX40): a trip that steps, or stands aside with no walk to a target, keeps its leg's give-up "
          "(mutant: the order takes every give-up)");
    bool none = true;
    for (bool const look : {false, true})
        for (bool const held : {false, true})
            for (bool const carried : {false, true})
                none =
                    none && X::YieldOf(quest, true, false, true, look, held, carried) == TripYield::Step &&
                    X::YieldOf(quest, true, true, false, look, held, carried) == TripYield::Step &&
                    X::YieldOf(StatusEnd::STATUS_GO_GRIND, true, true, true, look, held, carried) == TripYield::Step &&
                    X::YieldOf(StatusEnd::STATUS_TRAVEL_FLIGHT, true, true, true, look, held, carried) ==
                        TripYield::Step &&
                    X::YieldOf(quest, false, true, true, look, held, carried) == TripYield::Step;
    Check(none,
          "trip yield: a flight or vessel (not on foot), a vessel's leg (not a walk), another holder's trip and "
          "a quest without an order step the trip whatever the look and the hold (mutant: the givers' gate or "
          "the holder dropped)");
    // The follower and the executor in turn, as NewRpgTravelAction and DoOrder run them: the executor runs only on a
    // yielded tick and then records whether its approach waits on the trip (DoQuest::tripCarried). An approach that
    // waits turns the answer to Step once and keeps it for the whole trip; one that acts by itself keeps the target
    for (bool const waits : {false, true})
    {
        bool carried = false;
        std::uint32_t changes = 0;
        std::uint32_t stepped = 0;
        TripYield last = TripYield::Target;
        for (std::uint32_t tick = 0; tick < 60; ++tick)
        {
            TripYield const yield = X::YieldOf(quest, true, true, true, tick % 2 == 0, true, carried);
            changes += yield != last ? 1 : 0;
            stepped += yield == TripYield::Step ? 1 : 0;
            last = yield;
            if (yield != TripYield::Step)
                carried = waits;
        }
        std::string const what = waits ? "waits" : "acts";
        Check(waits ? changes == 1 && stepped == 59 : changes == 0 && stepped == 0,
              "trip yield (PN48 fix): over 60 ticks a held target whose approach waits on the trip turns the trip to "
              "step once and for good, and one the engage reaches by itself holds the trip aside throughout (mutant: "
              "the wait read anew each tick, flipping between the two): " +
                  what);
    }
}

// Planner-3 PV5 (QuestFieldExec::KeepsApproach): the approach's memory of a trip first is its target's alone
void TripOfTarget()
{
    using X::TripYield;
    Check(X::KeepsApproach(false, false) && X::KeepsApproach(false, true),
          "trip of target: a memory without a trip first is kept, whatever the target (mutant: every other target "
          "drops the memory)");
    Check(X::KeepsApproach(true, true),
          "trip of target: the held target keeps its own trip first (mutant: every trip first dropped)");
    Check(!X::KeepsApproach(true, false),
          "trip of target: a trip first taken for another target is dropped (mutant: every memory kept)");
    // The w8 sequence (bot 51), with YieldOf beside the rule: target 1's region needs a trip, at SWITCH the order holds
    // target 2 instead (ClearTarget clears the carry, not the memory). The trip is held from the tick after the search
    // that asked for it; while one is held the executor runs only on a yielded tick
    for (bool const secondNeedsTrip : {false, true})
    {
        constexpr int SWITCH = 10;
        bool byTrip = false;
        int object = 0;
        bool tripHeld = false;
        bool carried = false;
        int searches = 0;
        int foreignDrives = 0;
        int moved = -1;
        int stepped = -1;
        for (int tick = 0; tick < 60; ++tick)
        {
            int const held = tick < SWITCH ? 1 : 2;
            if (tick == SWITCH)
            {
                carried = false;
                stepped = -1;
            }
            if (tripHeld && X::YieldOf(StatusEnd::STATUS_DO_QUEST, true, true, true, tick % 2 == 0, true, carried) ==
                                TripYield::Step)
            {
                if (stepped < 0)
                    stepped = tick;
                continue;
            }
            if (!X::KeepsApproach(byTrip, object == held))
            {
                byTrip = false;
                object = 0;
            }
            if (byTrip)
            {
                foreignDrives += object != held ? 1 : 0;
                tripHeld = true;
            }
            else if (object != held)
            {
                searches += held == 1 ? 1 : 0;
                object = held;
                byTrip = held == 1 || secondNeedsTrip;
            }
            if (!byTrip && held == 2 && moved < 0)
                moved = tick;
            carried = byTrip && object == held;
        }
        std::string const what = secondNeedsTrip ? "the next needs a trip" : "the next is local";
        Check(searches == 1,
              "trip of target: the first target's trip first is searched once and carried (mutant: the "
              "own trip dropped and searched again every tick): " +
                  what);
        Check(foreignDrives == 0,
              "trip of target: no tick drives the let-go target's trip (mutant: every memory kept, "
              "the bot stands to the walk stall): " +
                  what);
        if (secondNeedsTrip)
            Check(byTrip && object == 2 && stepped >= 0 && stepped <= SWITCH + 2,
                  "trip of target: a next target that needs a trip takes its own and the trip steps (mutant: every "
                  "memory kept)");
        else
            Check(moved >= SWITCH && moved < SWITCH + 2,
                  "trip of target: a local next target moves within two ticks (mutant: every memory kept, no search "
                  "for it)");
    }
}

// Planner PN48 fix (QuestFailRows::Counts): the order's executor looks every SCAN_MS on a held trip, but the trip
// adds at most GAP_MS to the stall sum; a turned-aside engage counts as ordered work
void TripStall()
{
    namespace F = Planner::QuestFailRows;
    Check(F::Counts(false, false) && F::Counts(true, true) && !F::Counts(true, false),
          "trip stall: a tick off a trip and an engage the trip is aside for count; a yielded look on a trip does "
          "not (mutant: every executor tick counts)");
    constexpr std::uint32_t QUEST = 7;
    constexpr std::uint32_t START = 1000;
    std::uint32_t const limit = F::LimitMs(false);
    for (bool const gated : {true, false})
    {
        F::Sums sums;
        bool row = false;
        std::uint32_t now = START;
        row = F::Tick(sums, QUEST, 3, now, limit).has_value() || row;
        // A 12-minute trip with a look every SCAN_MS and a 30 s engage aside after 6 minutes, then a tick off it
        for (std::uint32_t ms = 0; ms < 12 * F::MINUTE_MS; ms += X::SCAN_MS)
        {
            now = START + X::SCAN_MS + ms;
            bool const aside = ms >= 6 * F::MINUTE_MS && ms < 6 * F::MINUTE_MS + 30 * 1000;
            if (!gated || F::Counts(true, aside))
                row = F::Tick(sums, QUEST, 3, now, limit).has_value() || row;
        }
        row = F::Tick(sums, QUEST, 3, now + X::SCAN_MS, limit).has_value() || row;
        std::uint32_t const worked = sums.quests.empty() ? 0 : sums.quests[0].workedMs;
        if (gated)
            Check(!row && worked <= 2 * F::GAP_MS + 30 * 1000,
                  "trip stall: a 12-minute trip with one 30 s engage aside adds two pauses of at most GAP_MS and the "
                  "engage, and writes no QuestStall row (mutant: the trip's looks add up): " +
                      std::to_string(worked) + " ms");
        else
            Check(row, "trip stall: the ungated looks would add the trip's length and write a row (the mutant shows)");
    }
}

// Groups-guilds WS17e (WS.49): the spot a quest group works a stop around (X::Spot, X::SpotAnswer, the code the board
// entry and the look run), over generated stops: 2 to 4 members over 5 to 40 scattered creatures and objects, whose
// orders begin at random rounds (some never) 60 to 200 yd off, fights of 1 to 3 looks, deaths, absences and members
// that vanish without a release. Round 6: a member asks the spot from its order's first look, arrived or on its way,
// and the first look that sees a target sets it where the member stands (ReadSpot's `found`). A round is one look of
// each member present (2 s); the look's pick is the nearest. Round 8: a member holding a target more than 5 yd off is
// on its way to it, and the executor's switch look (SeekTarget from EngageHeld) may take a free one twice as near,
// within helpYards of the spot when the hold was a spot take; the member stands at its target after that round. By
// the harness's own rules:
//  1. every candidate taken, or switched to, stands within helpYards of the spot;
//  2. the spot moves only while no present member holds a target, so two members never move it in turn without a
//     take between (a move is its mover's take);
//  3. with candidates left and every member present, a take comes within candidates * 2 + members rounds;
//  4. a member that never arrives, or vanishes, holds the spot up no longer than that and the lapse (SPOT_BUSY_MS).
// Each mutant (a rule the harness takes out) must break one of them
enum class SpotMutant : std::uint8_t
{
    None,
    NoFilter,    // a take from every candidate, not only those at the spot
    IgnoreIdle,  // the spot moves while a member fights there
    NoMove,      // the spot never moves
    NoRelease,   // a kill, death or absence releases no mark
    NoLapse,     // a mark never lapses
    OwnWay,      // round 6's fault: a member on its way (over 60 yd from the stop) takes by its own look, no spot
    FreeSwitch   // round 7's fault: the switch on the way to a spot target takes the nearer one wherever it stands
};

struct SpotCounts
{
    std::size_t runs{0};
    std::size_t rounds{0};
    std::size_t takes{0};
    std::size_t moves{0};
    std::size_t walks{0};
    std::size_t switches{0};
    std::size_t absentRuns{0};
    std::size_t farTakes{0};
    std::size_t busyMoves{0};
    std::size_t stalls{0};
    std::size_t heldUp{0};
    std::size_t maxStall{0};
    std::size_t maxHeld{0};
    std::string first;

    std::size_t Faults() const { return farTakes + busyMoves + stalls + heldUp; }
};

struct SpotMember
{
    std::uint64_t guid{0};
    int arrival{-1};  // the round it arrives; -1: never
    float x{0.0f};
    float y{0.0f};
    bool arrived{false};
    bool dead{false};
    bool vanished{false};
    int awayRounds{0};
    std::uint64_t target{0};  // the candidate it holds; 0: none
    bool spotTake{false};     // the hold was a take at the spot (its switch keeps to the spot)
    int fightLeft{0};

    bool Present() const { return arrived && !dead && !vanished && !awayRounds; }
};

SpotCounts SpotRuns(std::uint32_t seed, SpotMutant mutant, std::size_t runs)
{
    constexpr float HELP = 30.0f;  // AwarenessRules::STRENGTH.helpYards
    constexpr std::uint32_t LOOK_MS = 2000;
    constexpr int MAX_ROUNDS = 600;
    constexpr std::size_t LAPSE_ROUNDS = X::SPOT_BUSY_MS / LOOK_MS + 1;
    std::mt19937 random(seed);
    auto const integer = [&random](int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); };
    auto const real = [&random](float low, float high)
    { return std::uniform_real_distribution<float>(low, high)(random); };
    auto const chance = [&real](float p) { return real(0.0f, 1.0f) < p; };
    auto const inDisk = [&real](float radius, float& x, float& y)
    {
        float const angle = real(0.0f, 2.0f * std::numbers::pi_v<float>);
        float const r = radius * std::sqrt(real(0.0f, 1.0f));
        x = r * std::cos(angle);
        y = r * std::sin(angle);
    };
    SpotCounts counts;
    for (std::size_t run = 0; run < runs; ++run)
    {
        std::uint32_t const base = run % 3 == 0 ? 0xFFFFFFFFu - static_cast<std::uint32_t>(integer(0, 60000))
                                                : static_cast<std::uint32_t>(integer(1, 1 << 30));
        std::vector<X::Candidate> field;
        for (int c = integer(5, 40); c > 0; --c)
        {
            X::Candidate candidate;
            candidate.guid = field.size() + 1;
            candidate.kind = chance(0.25f) ? FieldKind::Object : FieldKind::Creature;
            inDisk(120.0f, candidate.x, candidate.y);
            field.push_back(candidate);
        }
        std::vector<SpotMember> members(static_cast<std::size_t>(integer(2, 4)));
        bool absent = false;
        for (std::size_t i = 0; i < members.size(); ++i)
        {
            members[i].guid = 100 + i;
            members[i].arrival = !i ? 0 : chance(0.15f) ? -1 : integer(0, 8);
            float const angle = real(0.0f, 2.0f * std::numbers::pi_v<float>);
            float const off = real(60.0f, 200.0f);
            members[i].x = off * std::cos(angle);
            members[i].y = off * std::sin(angle);
            absent = absent || members[i].arrival < 0;
        }
        counts.absentRuns += absent ? 1 : 0;
        ++counts.runs;
        X::Spot spot;
        std::size_t stall = 0;
        std::size_t held = 0;
        bool stalled = false;
        bool heldUp = false;
        auto const note = [&counts, seed, run](std::string const& what, int round)
        {
            if (counts.first.empty())
                counts.first = what + " (seed " + std::to_string(seed) + " run " + std::to_string(run) + " round " +
                               std::to_string(round) + ")";
        };
        auto const release = [&spot, mutant](SpotMember& member)
        {
            member.target = 0;
            if (mutant != SpotMutant::NoRelease)
                spot.Release(member.guid);
        };
        for (int round = 0; round < MAX_ROUNDS && !field.empty(); ++round)
        {
            ++counts.rounds;
            std::uint32_t const nowMs = base + static_cast<std::uint32_t>(round) * LOOK_MS;
            bool took = false;
            std::vector<std::size_t> order(members.size());
            for (std::size_t i = 0; i < order.size(); ++i)
                order[i] = i;
            std::shuffle(order.begin(), order.end(), random);
            for (std::size_t const i : order)
            {
                SpotMember& member = members[i];
                if (!member.arrived && member.arrival == round)
                    member.arrived = true;
                if (member.awayRounds)
                {
                    --member.awayRounds;
                    continue;
                }
                if (!member.Present())
                    continue;
                if (member.target)
                {
                    auto const held = std::find_if(field.begin(), field.end(), [&member](X::Candidate const& c)
                                                   { return c.guid == member.target; });
                    float const yards = held == field.end() ? 0.0f : std::hypot(held->x - member.x, held->y - member.y);
                    if (yards > 5.0f)
                    {
                        // On its way: the switch look takes a free target twice as near, kept to the spot
                        X::Candidate const* nearer = nullptr;
                        float best = yards * 0.5f;
                        for (X::Candidate const& candidate : field)
                        {
                            float const d = std::hypot(candidate.x - member.x, candidate.y - member.y);
                            bool const kept = !member.spotTake || mutant == SpotMutant::FreeSwitch ||
                                              std::hypot(candidate.x - spot.x, candidate.y - spot.y) <= HELP;
                            if (d < best && kept &&
                                std::none_of(
                                    members.begin(), members.end(),
                                    [&candidate](SpotMember const& other) { return other.target == candidate.guid; }))
                            {
                                nearer = &candidate;
                                best = d;
                            }
                        }
                        X::Candidate const& to = nearer ? *nearer : *held;
                        if (nearer)
                        {
                            ++counts.switches;
                            member.target = nearer->guid;
                            if (member.spotTake && std::hypot(to.x - spot.x, to.y - spot.y) > HELP + 1e-3f)
                            {
                                ++counts.farTakes;
                                note("a switch " + std::to_string(std::hypot(to.x - spot.x, to.y - spot.y)) +
                                         " yd from the spot",
                                     round);
                            }
                        }
                        member.x = to.x;
                        member.y = to.y;
                    }
                    if (--member.fightLeft > 0)
                    {
                        spot.Busy(member.guid, nowMs);
                        continue;
                    }
                    std::uint64_t const killed = member.target;
                    std::erase_if(field, [killed](X::Candidate const& candidate) { return candidate.guid == killed; });
                    release(member);
                    continue;
                }
                std::vector<X::Candidate> look;
                for (X::Candidate const& candidate : field)
                    if (std::none_of(members.begin(), members.end(),
                                     [&candidate](SpotMember const& other) { return other.target == candidate.guid; }))
                        look.push_back(candidate);
                std::vector<X::Candidate> const all = look;
                bool const onWay = mutant == SpotMutant::OwnWay && std::hypot(member.x, member.y) > 60.0f;
                if (!spot.set && !look.empty() && !onWay)
                    spot.Arrive(1, member.x, member.y, 0.0f);
                bool const idle =
                    mutant == SpotMutant::IgnoreIdle ||
                    (mutant == SpotMutant::NoLapse ? std::none_of(spot.busy.begin(), spot.busy.end(),
                                                                  [](X::SpotMark const& mark) { return mark.guid; })
                                                   : spot.Idle(nowMs));
                X::SpotChoice const choice = X::SpotAnswer(look, spot, member.x, member.y, idle, HELP);
                X::SpotWord word = onWay ? X::SpotWord::Take : choice.word;
                if (onWay)
                    look = all;
                if (word == X::SpotWord::Move && mutant == SpotMutant::NoMove)
                    word = X::SpotWord::Stay;
                if (word == X::SpotWord::Take && mutant == SpotMutant::NoFilter)
                    look = all;
                if (word == X::SpotWord::Walk)
                {
                    member.x = choice.x + real(-3.0f, 3.0f);
                    member.y = choice.y + real(-3.0f, 3.0f);
                    ++counts.walks;
                    continue;
                }
                if (word == X::SpotWord::Stay || look.empty())
                    continue;
                X::Candidate const pick = *std::min_element(look.begin(), look.end(),
                                                            [&member](X::Candidate const& a, X::Candidate const& b)
                                                            {
                                                                return std::hypot(a.x - member.x, a.y - member.y) <
                                                                       std::hypot(b.x - member.x, b.y - member.y);
                                                            });
                if (word == X::SpotWord::Move)
                {
                    ++counts.moves;
                    if (std::any_of(members.begin(), members.end(), [&member](SpotMember const& other)
                                    { return &other != &member && other.Present() && other.target; }))
                    {
                        ++counts.busyMoves;
                        note("the spot moved while a member held a target", round);
                    }
                    spot.MoveTo(pick.x, pick.y, 0.0f);
                }
                if (std::hypot(pick.x - spot.x, pick.y - spot.y) > HELP + 1e-3f)
                {
                    ++counts.farTakes;
                    note("a take " + std::to_string(std::hypot(pick.x - spot.x, pick.y - spot.y)) + " yd from the spot",
                         round);
                }
                member.target = pick.guid;
                member.spotTake = !onWay;
                member.fightLeft = integer(1, 3);
                spot.Busy(member.guid, nowMs);
                ++counts.takes;
                took = true;
            }
            for (SpotMember& member : members)
            {
                if (!member.Present())
                    continue;
                if (member.target && chance(0.01f))
                {
                    member.dead = true;
                    release(member);
                }
                else if (chance(0.01f))
                {
                    member.awayRounds = integer(3, 10);
                    release(member);
                }
                else if (member.target && chance(0.004f))
                {
                    member.vanished = true;  // gone without a release: its mark lapses
                    member.target = 0;
                }
            }
            if (field.empty())
                break;
            bool const allPresent =
                std::all_of(members.begin(), members.end(), [](SpotMember const& m) { return m.Present(); });
            bool const anyPresent =
                std::any_of(members.begin(), members.end(), [](SpotMember const& m) { return m.Present(); });
            stall = allPresent && !took ? stall + 1 : 0;
            counts.maxStall = std::max(counts.maxStall, stall);
            if (stall > field.size() * 2 + members.size() && !stalled)
            {
                stalled = true;
                ++counts.stalls;
                note("no take in " + std::to_string(stall) + " rounds with every member present", round);
            }
            held = anyPresent && !allPresent && !took ? held + 1 : 0;
            counts.maxHeld = std::max(counts.maxHeld, held);
            if (held > field.size() * 2 + members.size() + LAPSE_ROUNDS && !heldUp)
            {
                heldUp = true;
                ++counts.heldUp;
                note("no take in " + std::to_string(held) + " rounds with a member absent", round);
            }
        }
    }
    return counts;
}

// Groups GR26a: a walker over a spot that moves (step lengths as the two nights: p10 40, median 90, p90 600 yd; yards
// to go median 171), deciding by `serves` whether its walk goes on. It stops within reach of its end, not on it
struct SpotStrolls
{
    int lost{0};     // never within reach of the spot's last place
    int dropped{0};  // walks ended though their end lay nearer to the spot and the walker was not at it yet
    int farther{0};  // kept walks that end neither at the spot nor nearer than the walker stands
};

template <typename Serves>
SpotStrolls SpotStroll(std::uint32_t seed, Serves serves)
{
    constexpr float REACH = 15.0f;
    constexpr float SPEED = 7.0f;
    std::mt19937 random(seed ^ 0x51A7F00Du);
    auto const real = [&random](float low, float high)
    { return std::uniform_real_distribution<float>(low, high)(random); };
    auto const step = [&real]
    {
        float const roll = real(0.0f, 1.0f);
        if (roll < 0.1f)
            return real(5.0f, 40.0f);
        if (roll < 0.5f)
            return real(40.0f, 90.0f);
        return roll < 0.9f ? real(90.0f, 600.0f) : real(600.0f, 900.0f);
    };
    SpotStrolls out;
    for (int run = 0; run < 2000; ++run)
    {
        float const way = real(0.0f, 6.283f);
        float const toGo = 171.0f * std::exp(real(-1.2f, 1.2f));
        float x = toGo * std::cos(way);
        float y = toGo * std::sin(way);
        float spotX = 0.0f;
        float spotY = 0.0f;
        float endX = 0.0f;
        float endY = 0.0f;
        int moves = static_cast<int>(real(0.0f, 5.99f));
        int next = static_cast<int>(real(1.0f, 40.0f));
        bool arrived = false;
        for (int tick = 0; tick < 3000 && !arrived; ++tick)
        {
            if (moves && tick == next)
            {
                float const angle = real(0.0f, 6.283f);
                float const yards = step();
                spotX += yards * std::cos(angle);
                spotY += yards * std::sin(angle);
                --moves;
                next += static_cast<int>(real(1.0f, 40.0f));
            }
            float const toSpot = std::hypot(x - spotX, y - spotY);
            if (!moves && toSpot <= REACH)
            {
                arrived = true;
                break;
            }
            float const endToSpot = std::hypot(endX - spotX, endY - spotY);
            float const toEnd = std::hypot(x - endX, y - endY);
            if (!serves(endToSpot, toSpot, toEnd, REACH))
            {
                out.dropped += toEnd > REACH && endToSpot < toSpot;
                endX = spotX;
                endY = spotY;
            }
            else if (toEnd > REACH)
                out.farther += endToSpot > REACH && endToSpot >= toSpot;
            float const d = std::hypot(endX - x, endY - y);
            float const move = std::min(SPEED, std::max(0.0f, d - REACH * 0.9f));
            if (move > 0.0f)
            {
                x += (endX - x) / d * move;
                y += (endY - y) / d * move;
            }
        }
        out.lost += !arrived;
    }
    return out;
}

// WS17f round 9 (SpotEndsTrip): a spot answer that holds the member ends the order's own trip unless it is a Walk the
// trip still serves (GR26a; run 8: the party lead's Stay left its trip running, and the follower walked it on)
void SpotTrips()
{
    using X::SpotWord;
    constexpr float REACH = 15.0f;
    {
        // Pathing-2 PB16a: on another map the coordinates say nothing: no arrival, however near they lie
        QuestOrderRun run;
        Check(X::ArrivesNow(run, X::OrderYards(true, 0.0f)) && !X::ArrivesNow(run, X::OrderYards(false, 0.0f)),
              "order yards (PB16a): no arrival on another map than the order's (mutant: the maps ignored)");
    }
    SpotStrolls const stroll = SpotStroll(1u, X::SpotWalkServes);
    Check(!stroll.lost, "spot walk: the walker reaches the spot's last place (" + std::to_string(stroll.lost) + ")");
    Check(!stroll.farther, "spot walk: a kept walk ends at the spot or nearer to it than the walker stands");
    Check(!stroll.dropped, "spot walk: no walk is ended while its end lies nearer than the walker stands (" +
                               std::to_string(stroll.dropped) + ")");
    SpotStrolls const today = SpotStroll(1u, [](float end, float, float, float reach) { return end <= reach; });
    Check(today.dropped > 0, "spot walk: mutant today's rule (only an end at the spot serves) is killed");
    SpotStrolls const keeping = SpotStroll(1u, [](float, float, float, float) { return true; });
    Check(keeping.lost > 0, "spot walk: mutant always keep is killed");

    Check(X::SpotEndsTrip(SpotWord::Stay, true, 0.0f, 0.0f, 0.0f, REACH) &&
              X::SpotEndsTrip(SpotWord::Stay, true, 80.0f, 200.0f, 100.0f, REACH),
          "spot trip: a Stay ends the held trip wherever it goes (mutant: the Stay left to the trip, run 8)");
    Check(
        X::SpotEndsTrip(SpotWord::Walk, true, REACH + 0.1f, 0.0f, 0.0f, REACH) &&
            !X::SpotEndsTrip(SpotWord::Walk, true, REACH, 0.0f, 0.0f, REACH) &&
            !X::SpotEndsTrip(SpotWord::Walk, true, 0.0f, 0.0f, 0.0f, REACH),
        "spot trip: a Walk ends a trip to elsewhere and keeps one to the spot (mutant: every walk's trip begun anew)");
    Check(!X::SpotEndsTrip(SpotWord::Walk, true, 90.0f, 200.0f, 110.0f, REACH) &&
              X::SpotEndsTrip(SpotWord::Walk, true, 90.0f, 80.0f, 110.0f, REACH) &&
              X::SpotEndsTrip(SpotWord::Walk, true, 12.0f, 20.0f, 10.0f, REACH),
          "spot trip: a walk goes on while its end is nearer than the member; not farther, not past its end");
    bool none = true;
    for (SpotWord const word : {SpotWord::Take, SpotWord::Move, SpotWord::Walk, SpotWord::Stay})
        for (float const yards : {0.0f, 80.0f})
            none = none && !X::SpotEndsTrip(word, false, yards, 0.0f, 0.0f, REACH) &&
                   (word == SpotWord::Walk || word == SpotWord::Stay ||
                    !X::SpotEndsTrip(word, true, yards, 0.0f, 0.0f, REACH));
    Check(none, "spot trip: no trip held ends nothing, and a Take or Move keeps the trip (the engage owns the walk)");
}

void SpotWalk(std::uint32_t seed)
{
    constexpr std::size_t RUNS = 3000;
    constexpr std::size_t MUTANT_RUNS = 600;
    SpotCounts const counts = SpotRuns(seed, SpotMutant::None, RUNS);
    std::printf(
        "spot: seed=%u runs=%zu rounds=%zu takes=%zu moves=%zu walks=%zu switches=%zu with-absent=%zu max-stall=%zu "
        "max-held=%zu\n",
        seed, counts.runs, counts.rounds, counts.takes, counts.moves, counts.walks, counts.switches, counts.absentRuns,
        counts.maxStall, counts.maxHeld);
    Check(counts.farTakes == 0, "spot (WS17e 1): every take and switch within helpYards of the spot; " +
                                    std::to_string(counts.farTakes) + " counterexamples " + counts.first);
    Check(counts.busyMoves == 0, "spot (WS17e 2): the spot moves only when idle; " + std::to_string(counts.busyMoves) +
                                     " counterexamples " + counts.first);
    Check(counts.stalls == 0,
          "spot (WS17e 3): with every member present a take within candidates * 2 + members "
          "rounds; " +
              std::to_string(counts.stalls) + " counterexamples " + counts.first);
    Check(counts.heldUp == 0, "spot (WS17e 4): an absent member holds the spot up no longer than the lapse; " +
                                  std::to_string(counts.heldUp) + " counterexamples " + counts.first);
    Check(counts.takes > RUNS * 5 && counts.moves > RUNS && counts.walks > 0 && counts.switches > 0 &&
              counts.absentRuns > RUNS / 10,
          "spot: the runs take, move the spot, walk, switch on the way and leave members absent");
    struct Expect
    {
        SpotMutant mutant;
        char const* name;
        std::size_t SpotCounts::* caught;
    };
    for (Expect const& expect : {Expect{SpotMutant::NoFilter, "no-filter", &SpotCounts::farTakes},
                                 Expect{SpotMutant::IgnoreIdle, "ignore-idle", &SpotCounts::busyMoves},
                                 Expect{SpotMutant::NoMove, "no-move", &SpotCounts::stalls},
                                 Expect{SpotMutant::NoRelease, "no-release", &SpotCounts::stalls},
                                 Expect{SpotMutant::NoLapse, "no-lapse", &SpotCounts::heldUp},
                                 Expect{SpotMutant::OwnWay, "own-way", &SpotCounts::farTakes},
                                 Expect{SpotMutant::FreeSwitch, "free-switch", &SpotCounts::farTakes}})
    {
        SpotCounts const broken = SpotRuns(seed, expect.mutant, MUTANT_RUNS);
        std::printf("spot mutant %s: far=%zu busy-moves=%zu stalls=%zu held-up=%zu\n", expect.name, broken.farTakes,
                    broken.busyMoves, broken.stalls, broken.heldUp);
        Check(broken.*expect.caught > 0, std::string("spot: the mutant ") + expect.name + " is caught");
    }
    // WS19a: the group's spot is the wait place (and moves on from a dead place) only for a field order at a node's
    // point (AskSpot reads HasPoint): a hand-in order with kills on its way keeps its giver as its aim (run 3: the spot
    // as its place held every member at the idle spot until the walk bound)
    {
        QuestOrderRun held;
        held.order.node = 880;
        held.order.word = QuestOrderWord::HandIn;
        Check(!X::HasPoint(held), "spot: a hand-in order at a node keeps its own aim");
        held.order.word = QuestOrderWord::Field;
        Check(X::HasPoint(held), "spot: a field order at a node waits at the spot");
        held.aimNpc = true;
        Check(!X::HasPoint(held), "spot: a field order aimed at its creature keeps its own aim");
    }
    // Hand cases: the spot's state
    X::Spot spot;
    std::vector<X::Candidate> none;
    Check(X::SpotAnswer(none, spot, 0.0f, 0.0f, true, 30.0f).word == X::SpotWord::Stay, "spot: unset, nothing: stay");
    spot.Arrive(7, 10.0f, 0.0f, 0.0f);
    spot.Arrive(7, 90.0f, 0.0f, 0.0f);
    Check(spot.set && spot.node == 7 && spot.x == 10.0f, "spot: the first arrival sets it, a later one keeps it");
    spot.Busy(101, 1000);
    spot.Busy(102, 1000);
    Check(!spot.Idle(1000 + X::SPOT_BUSY_MS - 1) && spot.Idle(1000 + X::SPOT_BUSY_MS),
          "spot: a mark lapses SPOT_BUSY_MS after its last renewal");
    spot.Release(101);
    Check(!spot.Idle(2000), "spot: a release drops only its member's mark");
    spot.Release(102);
    Check(spot.Idle(2000), "spot: idle with every mark released");
    spot.Busy(103, 0xFFFFFF00u);
    Check(!spot.Idle(500), "spot: a mark lives across the clock's wrap");
    spot.Arrive(8, 0.0f, 0.0f, 0.0f);
    Check(spot.node == 8 && spot.x == 0.0f && spot.Idle(500), "spot: a spot of another stop gives way, marks and all");
    auto const at = [](float x, float y)
    {
        X::Candidate candidate;
        candidate.x = x;
        candidate.y = y;
        return candidate;
    };
    std::vector<X::Candidate> look{at(20.0f, 0.0f), at(100.0f, 0.0f)};
    Check(X::SpotAnswer(look, spot, 200.0f, 0.0f, false, 30.0f).word == X::SpotWord::Take && look.size() == 1 &&
              look.front().x == 20.0f,
          "spot: a look keeps only what stands within helpYards of the spot, wherever the member stands");
    look = {at(100.0f, 0.0f)};
    X::SpotChoice const walk = X::SpotAnswer(look, spot, 200.0f, 0.0f, true, 30.0f);
    Check(walk.word == X::SpotWord::Walk && walk.x == 0.0f && look.size() == 1,
          "spot: none there and the member far: it walks to the spot");
    Check(X::SpotAnswer(look, spot, 10.0f, 0.0f, true, 30.0f).word == X::SpotWord::Move,
          "spot: none there, at the spot and idle: the spot moves");
    Check(X::SpotAnswer(look, spot, 10.0f, 0.0f, false, 30.0f).word == X::SpotWord::Stay,
          "spot: none there, at the spot and busy: stay");
    look.clear();
    Check(X::SpotAnswer(look, spot, 10.0f, 0.0f, true, 30.0f).word == X::SpotWord::Stay,
          "spot: nothing left at all: stay");
}

// The spot leaves its node, seen empty until `untilMs`, for the next
void LeaveEmpty(X::Spot& spot, X::PlaceNode const& next, std::uint32_t untilMs, std::uint32_t nowMs)
{
    X::EmptyNote const left{spot.at, untilMs};
    spot.NoteEmpty({&left, 1}, nowMs);
    spot.MoveOn(next);
}

// Groups-guilds WS19e (WS.71): the dead stop. A spot whose look finds nothing at all, the member at it and the spot
// idle, moves on to the nearest node of the place a present member needs and the group has not left empty since its
// respawn; with none left the group waits as a lone bot does. Invariants over generated places and clocks (the wrap
// included), then the notes across moves, respawns and stops
void SpotNext(std::uint32_t seed)
{
    constexpr float HELP = 30.0f;
    constexpr std::uint32_t NODES = 6;
    std::mt19937 random(seed ^ 0x19E5D3A1u);
    auto const roll = [&random](std::uint32_t below) { return static_cast<std::uint32_t>(random() % below); };
    auto const coarse = [&roll]() { return static_cast<float>(roll(13)) * 50.0f - 300.0f; };  // ties happen
    std::uint32_t broken = 0;
    std::uint32_t moved = 0;
    std::uint32_t waited = 0;
    std::string first;
    for (std::uint32_t trial = 0; trial < 4000; ++trial)
    {
        std::uint32_t const now = static_cast<std::uint32_t>(random());
        std::array<std::pair<float, float>, NODES + 1> points{};
        for (auto& point : points)
            point = {coarse(), coarse()};
        std::vector<X::PlaceNode> place(roll(9));
        for (X::PlaceNode& entry : place)
        {
            entry.node = 1 + roll(NODES);
            entry.x = points[entry.node].first;
            entry.y = points[entry.node].second;
            entry.needed = roll(3) != 0;
        }
        X::Spot spot;
        std::uint32_t const stop = 1 + roll(NODES);
        spot.Arrive(stop, points[stop].first, points[stop].second, 0.0f);
        for (std::uint32_t node = 1; node <= NODES; ++node)
            if (!roll(3))
                spot.empty.push_back({node, roll(2) ? now + 1 + roll(200000) : now - roll(200000)});
        bool const idle = roll(4) != 0;
        bool const atSpot = roll(4) != 0;
        float const mx = spot.x + (atSpot ? 5.0f : 200.0f);
        std::vector<X::Candidate> look;
        if (!roll(3))
        {
            X::Candidate candidate;
            candidate.x = spot.x + (roll(2) ? 10.0f : 120.0f);
            candidate.y = spot.y;
            look.push_back(candidate);
        }
        std::vector<X::Candidate> legacyLook = look;
        X::SpotChoice const answer = X::SpotAnswer(look, spot, mx, spot.y, idle, HELP, place, now);
        X::SpotChoice const legacy = X::SpotAnswer(legacyLook, spot, mx, spot.y, idle, HELP);
        bool const dead = look.empty() && idle && atSpot && !place.empty();
        auto const eligible = [&spot, now](X::PlaceNode const& entry)
        { return entry.needed && entry.node != spot.at && !spot.SeenEmpty(entry.node, now); };
        auto const yards = [&spot](float x, float y) { return std::hypot(x - spot.x, y - spot.y); };
        bool ok = true;
        std::string why;
        if (!dead)
        {
            ok = answer.word == legacy.word && answer.word != X::SpotWord::Next && answer.word != X::SpotWord::Wait;
            why = "a look with something, a busy spot, a far member or no place answers as before";
        }
        else if (legacy.word != X::SpotWord::Stay)
        {
            ok = false;
            why = "the dead stop's case stood before";
        }
        else if (answer.word == X::SpotWord::Next)
        {
            ++moved;
            bool const listed = std::any_of(place.begin(), place.end(), [&answer, &eligible](X::PlaceNode const& e)
                                            { return e.node == answer.node && eligible(e); });
            bool const nearest = std::none_of(place.begin(), place.end(),
                                              [&](X::PlaceNode const& e)
                                              {
                                                  float const a = yards(e.x, e.y);
                                                  float const b = yards(answer.x, answer.y);
                                                  return eligible(e) && (a < b || (a == b && e.node < answer.node));
                                              });
            ok = listed && nearest && answer.x == points[answer.node].first;
            why = "it moves on only to a needed node it has not left empty and is not at, the nearest (ties by id)";
        }
        else if (answer.word == X::SpotWord::Wait)
        {
            ++waited;
            ok = std::none_of(place.begin(), place.end(), eligible);
            why = "it waits only with every needed node of the place noted or stood at";
        }
        else
        {
            ok = false;
            why = "an empty look at an idle spot with the place given moves on or waits";
        }
        if (!ok && !broken++)
            first = why + " (trial " + std::to_string(trial) + ")";
    }
    Check(!broken && moved && waited, "spot next: " + std::to_string(broken) + " broken of 4000 (" +
                                          std::to_string(moved) + " moves, " + std::to_string(waited) + " waits) " +
                                          first);

    // Hand cases: node 1 the stop, 2 needed at 100 yd, 3 unneeded at 50 yd, 4 needed at 150 yd
    std::vector<X::PlaceNode> const place{{1, 0.0f, 0.0f, 0.0f, true},
                                          {3, 50.0f, 0.0f, 0.0f, false},
                                          {2, 100.0f, 0.0f, 1.0f, true},
                                          {4, 0.0f, 150.0f, 2.0f, true}};
    constexpr std::uint32_t RESPAWN = 180000;
    X::Spot spot;
    spot.Arrive(1, 0.0f, 0.0f, 0.0f);
    std::vector<X::Candidate> none;
    std::uint32_t now = 1000;
    X::SpotChoice next = X::SpotAnswer(none, spot, 0.0f, 0.0f, true, HELP, place, now);
    Check(next.word == X::SpotWord::Next && next.node == 2 && next.x == 100.0f && next.z == 1.0f,
          "spot next: nothing at the stop: on to the nearest node a member needs, past one nobody needs");
    Check(X::SpotAnswer(none, spot, 0.0f, 0.0f, false, HELP, place, now).word == X::SpotWord::Stay &&
              X::SpotAnswer(none, spot, 200.0f, 0.0f, true, HELP, place, now).word == X::SpotWord::Walk,
          "spot next: a busy spot stands, a far member walks to the spot");
    Check(X::SpotAnswer(none, spot, 0.0f, 0.0f, true, HELP).word == X::SpotWord::Stay,
          "spot next: without the place the answer is as before");
    // The walk through a dead place: each needed node once, then the lone wait; the stop and the marks stay
    spot.Busy(101, now - X::SPOT_BUSY_MS);
    std::vector<std::uint32_t> visits;
    for (int step = 0; step < 6 && next.word == X::SpotWord::Next; ++step)
    {
        visits.push_back(next.node);
        LeaveEmpty(spot, {next.node, next.x, next.y, next.z, true}, now + RESPAWN, now);
        now += 20000;
        next = X::SpotAnswer(none, spot, spot.x, spot.y, true, HELP, place, now);
    }
    Check(visits == std::vector<std::uint32_t>{2, 4} && next.word == X::SpotWord::Wait && spot.at == 4 &&
              spot.node == 1 && spot.x == 0.0f && spot.y == 150.0f && spot.SeenEmpty(1, now) &&
              spot.SeenEmpty(2, now) && !spot.SeenEmpty(4, now) && spot.busy[0].guid == 101,
          "spot next: through a dead place each needed node once, never back, then the lone bot's wait; the held "
          "stop and the marks stay");
    spot.Arrive(1, 500.0f, 0.0f, 0.0f);
    Check(spot.at == 4 && spot.empty.size() == 2, "spot next: an arrival at the same stop keeps the notes");
    now = 1000 + RESPAWN;
    next = X::SpotAnswer(none, spot, spot.x, spot.y, true, HELP, place, now);
    Check(next.word == X::SpotWord::Next && next.node == 1 && !spot.SeenEmpty(1, now) && spot.SeenEmpty(2, now),
          "spot next: a note lapses at its node's respawn, and the node is worked again");
    LeaveEmpty(spot, {1, 0.0f, 0.0f, 0.0f, true}, now + RESPAWN, now);
    Check(spot.empty.size() == 2 && spot.SeenEmpty(4, now) && spot.SeenEmpty(2, now) && !spot.SeenEmpty(1, now),
          "spot next: a move drops the lapsed notes and notes the node left");
    X::Spot wrapped;
    wrapped.Arrive(1, 0.0f, 0.0f, 0.0f);
    LeaveEmpty(wrapped, {2, 100.0f, 0.0f, 0.0f, true}, 0x00000100u, 0xFFFFFF00u);
    Check(wrapped.SeenEmpty(1, 0xFFFFFFF0u) && wrapped.SeenEmpty(1, 0x000000F0u) && !wrapped.SeenEmpty(1, 0x00000100u),
          "spot next: a note lives across the clock's wrap");
    spot.Arrive(9, 0.0f, 0.0f, 0.0f);
    Check(spot.empty.empty() && spot.at == 9, "spot next: a spot of another stop gives way, notes and all");
    LeaveEmpty(spot, {2, 100.0f, 0.0f, 0.0f, true}, now + RESPAWN, now);
    spot.Clear();
    Check(spot.empty.empty() && !spot.set, "spot next: the stop's end clears the notes");
}

// Planner-10 PK1 (PK.1): a group's empty look empties every place it saw. The walk of a group over a place with nothing
// alive, each look at the spot of the next hop: the nodes of the looks are noted (EmptiedByLook, EmptyLookAt) until
// their respawn. The mutant notes the spot's own node alone, as the group's spot did before
void SpotEmptyLook(std::uint32_t seed)
{
    constexpr float HELP = 30.0f;
    constexpr std::uint32_t RESPAWN = 180000;
    constexpr std::uint32_t STEP_MS = 7000;  // between two looks
    enum class Rule
    {
        Look,
        OwnNode
    };
    auto const lookAt =
        [](X::Spot& spot, std::vector<X::PlaceNode> const& place, Rule rule, std::uint32_t respawnMs, std::uint32_t now)
    {
        std::vector<X::PlaceNode> open = place;
        std::erase_if(open, [&spot, now](X::PlaceNode const& one) { return spot.SeenEmpty(one.node, now); });
        std::vector<X::EmptyNote> notes;
        for (X::PlaceNode const& one : X::EmptiedByLook(open, spot.x, spot.y, X::REACH_YARDS))
            if (rule == Rule::Look || one.node == spot.at)
                notes.push_back({one.node, now + respawnMs});
        return X::EmptyLookAt(spot, notes, place, spot.x, spot.y, HELP, now);
    };
    auto const hopsOf = [&](std::vector<X::PlaceNode> const& place, Rule rule, X::Spot& spot, std::uint32_t& now)
    {
        spot = {};
        spot.Arrive(place[0].node, place[0].x, place[0].y, place[0].z);
        std::uint32_t hops = 0;
        while (hops < 40 && lookAt(spot, place, rule, RESPAWN, now).word == X::SpotWord::Next)
        {
            ++hops;
            now += STEP_MS;
        }
        return hops;
    };

    // Twelve nodes inside one look; two halves of six, 150 yards apart
    std::vector<X::PlaceNode> one;
    std::vector<X::PlaceNode> halves;
    for (std::uint32_t i = 0; i < 12; ++i)
    {
        one.push_back({i + 1, static_cast<float>(i) * 8.0f, 0.0f, 0.0f, true, 7});
        halves.push_back({i + 1, static_cast<float>(i % 6) * 8.0f + (i < 6 ? 0.0f : 150.0f), 0.0f, 0.0f, true, 7});
    }
    X::Spot spot;
    std::uint32_t now = 1000;
    std::uint32_t const inOne = hopsOf(one, Rule::Look, spot, now);
    Check(!inOne && spot.at == 1 && spot.empty.size() == 12 && now == 1000,
          "spot look: twelve nodes inside one look give one Wait, not " + std::to_string(inOne) + " hops");
    std::uint32_t const inHalves = hopsOf(halves, Rule::Look, spot, now);
    Check(inHalves == 1 && spot.at == 7 && spot.empty.size() == 12,
          "spot look: two halves 150 yards apart give one hop, then Wait (" + std::to_string(inHalves) + " hops)");
    // The first half's respawn comes first: its nodes are open again, and the spot goes back to one of them
    std::uint32_t const due = 1000 + RESPAWN;
    bool const before = lookAt(spot, halves, Rule::Look, RESPAWN, due - 1).word == X::SpotWord::Wait;
    X::SpotChoice const back = lookAt(spot, halves, Rule::Look, RESPAWN, due);
    Check(before && back.word == X::SpotWord::Next && back.node == 6 && spot.at == 6,
          "spot look: a node whose respawn is due is open again, and the spot goes to it, not before");
    now = 1000;
    X::Spot mutant;
    std::uint32_t const mutantOne = hopsOf(one, Rule::OwnNode, mutant, now);
    now = 1000;
    std::uint32_t const mutantHalves = hopsOf(halves, Rule::OwnNode, mutant, now);
    Check(mutantOne == 11 && mutantHalves == 11, "spot look: the mutant that notes one node walks from node to node (" +
                                                     std::to_string(mutantOne) + " and " +
                                                     std::to_string(mutantHalves) + " hops)");

    // A kobold camp in a wood (lab17, quest 7): of the nodes within 100 yards of the member only 12003 and 12063 are in
    // its line of sight. The look asks none, so the five are empty and the next hop goes beyond it; with the two alone
    // noted the spot went to 28984, 62 yards off
    std::vector<X::PlaceNode> const camp = {
        {12003, -8810.0f, -179.0f, 82.0f, true, 7}, {12063, -8773.0f, -243.0f, 84.0f, true, 7},
        {25499, -8863.0f, -211.0f, 81.0f, true, 7}, {28872, -8788.0f, -126.0f, 84.0f, true, 7},
        {28903, -8839.0f, -176.0f, 81.0f, true, 7}, {28910, -8672.0f, -123.0f, 92.0f, true, 7},
        {28964, -8754.0f, 3.0f, 93.0f, true, 7},    {28984, -8748.0f, -204.0f, 87.0f, true, 7}};
    X::Spot wood;
    wood.Arrive(12003, -8804.0f, -231.0f, 82.0f);
    X::Spot sight = wood;
    X::SpotChoice const beyond = lookAt(wood, camp, Rule::Look, RESPAWN, 1000);
    std::array<X::EmptyNote, 2> const inSight = {{{12003, 1000 + RESPAWN}, {12063, 1000 + RESPAWN}}};
    X::SpotChoice const into = X::EmptyLookAt(sight, inSight, camp, sight.x, sight.y, HELP, 1000);
    Check(beyond.word == X::SpotWord::Next && beyond.node == 28872 && wood.empty.size() == 5 && into.node == 28984,
          "spot look: nodes behind trees are in the look, so the next hop goes beyond it (to " +
              std::to_string(beyond.node) + "; with a sight line to " + std::to_string(into.node) + ")");
    // A spot moved far from its node (a take, MoveTo) does not see it
    X::Spot moved;
    moved.Arrive(1, 0.0f, 0.0f, 0.0f);
    moved.MoveTo(150.0f, 0.0f, 0.0f);
    lookAt(moved, halves, Rule::Look, RESPAWN, 1000);
    Check(!moved.SeenEmpty(1, 1000) && moved.SeenEmpty(7, 1000),
          "spot look: the spot's node beyond the look's reach is not noted");
    // A busy spot or a member away from it keeps the spot and its notes as they were
    X::Spot busy;
    busy.Arrive(1, 0.0f, 0.0f, 0.0f);
    busy.Busy(101, 1000);
    X::SpotChoice const held = lookAt(busy, one, Rule::Look, RESPAWN, 1000);
    X::EmptyNote const note{1, 1000 + RESPAWN};
    X::Spot far;
    far.Arrive(1, 0.0f, 0.0f, 0.0f);
    X::SpotChoice const walk = X::EmptyLookAt(far, {&note, 1}, one, 200.0f, 0.0f, HELP, 1000);
    Check(held.word == X::SpotWord::Stay && busy.empty.empty() && walk.word == X::SpotWord::Walk && far.empty.empty(),
          "spot look: a busy spot and a member away from it note nothing");
    X::Spot twice;
    twice.Arrive(1, 0.0f, 0.0f, 0.0f);
    X::EmptyNote const later{1, 1000 + 2 * RESPAWN};
    twice.NoteEmpty({&note, 1}, 1000);
    twice.NoteEmpty({&later, 1}, 2000);
    Check(twice.empty.size() == 1 && !twice.SeenEmpty(1, 1000 + RESPAWN),
          "spot look: a second look does not prolong a running note (a wait without end)");

    // Generated places: no hop ends at a node an earlier look of the walk covered, Wait leaves none unseen,
    // and the same place with the mutant's notes breaks the first
    std::mt19937 random(seed ^ 0x10AB51C7u);
    auto const roll = [&random](std::uint32_t below) { return static_cast<std::uint32_t>(random() % below); };
    std::uint32_t covered = 0;
    std::uint32_t unseen = 0;
    std::uint32_t mutantCovered = 0;
    std::uint32_t hops = 0;
    for (std::uint32_t trial = 0; trial < 2000; ++trial)
    {
        std::vector<X::PlaceNode> place;
        std::uint32_t const count = 1 + roll(43);
        for (std::uint32_t i = 0; i < count; ++i)
            place.push_back({i + 1, static_cast<float>(roll(400)), static_cast<float>(roll(400)), 0.0f, true, 7});
        for (Rule const rule : {Rule::Look, Rule::OwnNode})
        {
            X::Spot walker;
            walker.Arrive(1, place[0].x, place[0].y, 0.0f);
            std::set<std::uint32_t> looked;
            std::uint32_t& wrong = rule == Rule::Look ? covered : mutantCovered;
            for (std::uint32_t step = 0; step <= count; ++step)
            {
                for (X::PlaceNode const& node : place)
                    if (std::hypot(node.x - walker.x, node.y - walker.y) <= 100.0f)
                        looked.insert(node.node);
                X::SpotChoice const choice = lookAt(walker, place, rule, RESPAWN, 5000);
                if (choice.word != X::SpotWord::Next)
                {
                    if (rule == Rule::Look && (choice.word != X::SpotWord::Wait || looked.size() != count))
                        ++unseen;
                    break;
                }
                wrong += looked.contains(choice.node) ? 1 : 0;
                hops += rule == Rule::Look ? 1 : 0;
            }
        }
    }
    Check(!covered && !unseen && hops && mutantCovered,
          "spot look: over 2000 places no hop goes to a node already seen empty (" + std::to_string(covered) + " of " +
              std::to_string(hops) + "; the mutant " + std::to_string(mutantCovered) + ") and none is left unseen at " +
              "the wait (" + std::to_string(unseen) + ")");
}

// Logic cost LH17 (LG.6): a model of the timed part of a sitting bot's check (the giver search, the relook, End, the
// look, the walk to a drawn place, the wait aside, the move on and the sit), run at the regular poll's checks and at
// the checks the order names (QuestOrderWait.h), both over the same updates of uneven length. Both must make the same
// decisions at the same times, and every mutant must fail that on some order
namespace
{
enum class WaitDecision : std::uint8_t
{
    Giver,
    Relook,
    Dropped,
    End,
    Look,
    Take,
    Arrive,
    Crowded,
    MoveOn,
    Sit
};

// The ms after the start, unwrapped
using WaitLog = std::vector<std::tuple<std::uint32_t, WaitDecision, int>>;

constexpr std::uint32_t WAIT_HORIZON_MS = 15 * MS_PER_MINUTE;
constexpr std::uint32_t WAIT_LONGEST_UPDATE_MS = 300;
constexpr std::uint64_t WAIT_GAME_MS = 1'000'000'000'000;  // the game clock at the start
constexpr std::size_t WAIT_CLOCKS = static_cast<std::size_t>(X::WaitClock::Count);
// A mutant below WAIT_CLOCKS leaves that clock out
constexpr std::size_t WAIT_NO_FLIGHT_END = WAIT_CLOCKS;    // the relook without the end of the flight's time
constexpr std::size_t WAIT_WHOLE_STEPS = WAIT_CLOCKS + 1;  // a wait of whole poll steps instead of the poll's clock
constexpr std::size_t WAIT_KEPT_GIVER = WAIT_CLOCKS + 2;   // the giver search's kept answer is taken
constexpr std::size_t WAIT_NO_MARGIN = WAIT_CLOCKS + 3;
constexpr std::size_t WAIT_MUTANTS = WAIT_CLOCKS + 4;
constexpr std::size_t WAIT_EXACT = WAIT_MUTANTS;  // the rule itself
constexpr std::size_t WAIT_POLLED = WAIT_MUTANTS + 1;
constexpr std::array<char const*, WAIT_MUTANTS> WAIT_MUTANT_NAMES = {
    "look",    "relook", "walk",  "stay",       "paid",       "quiet",      "sit",
    "move on", "aside",  "giver", "flight end", "poll clock", "kept giver", "margin"};

// One update of the bot: when it begins and how far into it the check reads the time
struct WaitUpdate
{
    std::uint32_t at{0};
    std::uint32_t late{0};
};
using WaitUpdates = std::vector<WaitUpdate>;

struct WaitSim
{
    QuestOrderRun run;
    std::uint32_t lastScan{0};
    std::uint32_t relookAt{0};
    std::array<std::uint32_t, 2> relook{};
    std::array<std::uint32_t, 2> passed{};
    AwarenessRules::FlightStretch stretch;
    bool group{false};             // a member at its group's spot: a move on makes the next look due at once
    std::uint32_t spawnAt{0};      // a target comes in sight then (0: never)
    std::int64_t asideEnd{0};      // the epoch second the wait aside runs out (0: no wait aside)
    std::uint64_t giverUntil{0};   // a refused giver in reach: the end of its time on the game clock (0: none)
    std::uint32_t giverKeptMs{0};  // how long the search keeps its answer
    std::uint32_t giverAt{0};      // when it last asked
    bool giverAnew{false};
    std::uint32_t walkUntil{0};  // on the walk to the next drawn place until then
    std::uint32_t walkMs{3000};
    std::uint32_t sitMs{20000};
    bool done{false};
    WaitLog log;
};

bool Reached(std::uint32_t now, std::uint32_t at) { return static_cast<std::int32_t>(now - at) >= 0; }

bool WaitFlight(WaitSim const& s, std::uint32_t now)
{
    AwarenessRules::StretchAt at;
    at.nowMs = now;
    return AwarenessRules::AfterSurvivedFlight(s.stretch, at);
}

// One check; true: it ended in the sit or the wait aside, where the order names its next check
bool WaitStep(WaitSim& s, std::uint32_t now, std::uint32_t at, std::uint64_t game)
{
    auto const note = [&s, at](WaitDecision decision, int value) { s.log.emplace_back(at, decision, value); };
    if (s.giverUntil && (s.giverAnew || now - s.giverAt >= s.giverKeptMs))
    {
        s.giverAt = now;
        s.giverAnew = false;
        if (game >= s.giverUntil)
        {
            note(WaitDecision::Giver, 0);
            s.done = true;
            return false;
        }
    }
    if (s.relookAt)
    {
        if (QuestExec::Relook(s.relook, s.relookAt, s.passed, WaitFlight(s, now), now))
        {
            s.lastScan = 0;
            note(WaitDecision::Relook, 0);
        }
        else if (!s.relookAt)
            note(WaitDecision::Dropped, 0);
    }
    if (s.walkUntil && Reached(now, s.walkUntil))
    {
        s.walkUntil = 0;
        s.run.placeAt = X::Stamp(now);
        note(WaitDecision::Arrive, 0);
    }
    if (std::optional<QuestOrderEnd> const end = X::End(s.run, now, false))
    {
        note(WaitDecision::End, static_cast<int>(*end));
        s.done = true;
        return false;
    }
    if (X::LookDue(s.lastScan, now - s.lastScan))
    {
        s.lastScan = X::Stamp(now);
        note(WaitDecision::Look, 0);
        if (s.spawnAt && Reached(now, s.spawnAt))
        {
            note(WaitDecision::Take, 0);
            s.done = true;
            return false;
        }
    }
    if (s.walkUntil)
        return false;
    if (s.asideEnd)
    {
        if (static_cast<std::int64_t>(game / 1000) < s.asideEnd)
            return true;
        note(WaitDecision::Crowded, 0);
        s.done = true;
        return false;
    }
    if (X::MovesOn(s.run, now))
    {
        X::StoodUp(s.run, now, false);
        note(WaitDecision::MoveOn, 0);
        if (s.group)
            s.lastScan = 0;
        else
        {
            X::TakePlace(s.run, s.run.waitSpot % 3 + 1, 0.0f, 0.0f, 0.0f);
            s.walkUntil = now + s.walkMs;
        }
        return false;
    }
    if (X::SitsDown(s.run, true, now))
    {
        X::SatDown(s.run, now, s.sitMs);
        note(WaitDecision::Sit, 0);
    }
    return true;
}

// The wait's due as the caller of the rule works it out
std::uint32_t WaitDue(WaitSim& s, std::size_t mutant, std::uint32_t now, std::uint64_t game)
{
    X::WaitStamps stamps;
    stamps.lastScan = s.lastScan;
    stamps.relookAt = s.relookAt;
    if (s.relookAt && mutant != WAIT_NO_FLIGHT_END && WaitFlight(s, now))
        stamps.flightMs = X::Left(now - s.stretch.startMs, AwarenessRules::ROW_SECONDS * 1000);
    if (s.asideEnd)
        stamps.asideMs = X::AsideLeftMs(s.asideEnd - static_cast<std::int64_t>(game / 1000));
    if (s.giverUntil)
        stamps.giverMs = X::GiverLeftMs(s.giverUntil, game);
    X::WaitDues dues = X::DuesOf(s.run, stamps, now);
    if (mutant < WAIT_CLOCKS)
        dues[mutant] = X::NOT_DUE;
    s.giverAnew = s.giverAnew || (mutant != WAIT_KEPT_GIVER && X::AsksGiverAnew(dues));
    return X::NextDueMs(dues);
}

struct WaitRun
{
    WaitLog log;
    std::vector<std::uint32_t> checks;
};

WaitRun RunWait(WaitSim s, std::uint32_t t0, std::uint32_t stepMs, WaitUpdates const& updates, std::size_t mutant)
{
    WaitRun out;
    X::PollClock clock;
    std::uint32_t before = 0;
    std::uint32_t left = 0;  // the mutant's wait of whole steps
    for (WaitUpdate const& update : updates)
    {
        std::uint32_t const elapsed = update.at - before;
        before = update.at;
        std::uint32_t const start = t0 + update.at;
        if (update.at)
        {
            left = X::Left(elapsed, left);
            if (mutant == WAIT_WHOLE_STEPS ? left != 0 : !clock.Tick(elapsed, start))
                continue;
        }
        std::uint32_t const now = start + update.late;
        std::uint64_t const game = WAIT_GAME_MS + update.at;
        out.checks.push_back(update.at);
        bool const waits = WaitStep(s, now, update.at, game);
        if (s.done)
            break;
        std::uint32_t const due = waits && mutant != WAIT_POLLED ? WaitDue(s, mutant, now, game) : 0;
        left = (due ? (due - 1) / stepMs + 1 : 1) * stepMs;
        clock.Name(mutant == WAIT_NO_MARGIN && due ? due + X::PollClock::MARGIN_MS : due, stepMs, now);
    }
    out.log = std::move(s.log);
    return out;
}

// The same log; with a search that keeps its answer, the named checks may find the giver before the poll's kept answer
// runs out, never after
bool SameWait(WaitSim const& s, std::uint32_t stepMs, WaitLog const& poll, WaitLog const& named)
{
    if (named == poll)
        return true;
    if (!s.giverKeptMs || named.empty() || poll.empty() || std::get<1>(named.back()) != WaitDecision::Giver)
        return false;
    std::size_t const shared = named.size() - 1;
    std::uint32_t const found = std::get<0>(named.back());
    if (poll.size() <= shared || !std::equal(named.begin(), named.end() - 1, poll.begin()))
        return false;
    // the poll's run ends by the giver, or by another end while its answer was kept
    return std::get<0>(poll[shared]) >= found &&
           std::get<0>(poll.back()) <= found + s.giverKeptMs + stepMs + WAIT_LONGEST_UPDATE_MS;
}

struct WaitTally
{
    std::uint32_t orders{0};
    std::uint32_t same{0};
    std::uint32_t giverSooner{0};
    std::uint32_t offPoll{0};
    std::uint32_t late{0};
    std::uint64_t pollChecks{0};
    std::uint64_t namedChecks{0};
    std::array<std::uint32_t, WAIT_MUTANTS> caught{};
    std::string firstDiff;
};

void CompareWait(WaitSim const& s, std::uint32_t t0, std::uint32_t stepMs, WaitUpdates const& updates,
                 std::string const& name, WaitTally& tally)
{
    WaitRun const poll = RunWait(s, t0, stepMs, updates, WAIT_POLLED);
    WaitRun const named = RunWait(s, t0, stepMs, updates, WAIT_EXACT);
    ++tally.orders;
    tally.pollChecks += poll.checks.size();
    tally.namedChecks += named.checks.size();
    if (SameWait(s, stepMs, poll.log, named.log))
        ++tally.same;
    else if (tally.firstDiff.empty())
        tally.firstDiff = name;
    if (named.log != poll.log)
        ++tally.giverSooner;
    if (!std::includes(poll.checks.begin(), poll.checks.end(), named.checks.begin(), named.checks.end()))
        ++tally.offPoll;
    for (std::size_t check = 1; check < named.checks.size(); ++check)
        if (named.checks[check] - named.checks[check - 1] >= X::SCAN_MS + stepMs + WAIT_LONGEST_UPDATE_MS)
            ++tally.late;
    for (std::size_t mutant = 0; mutant < WAIT_MUTANTS; ++mutant)
        if (!SameWait(s, stepMs, poll.log, RunWait(s, t0, stepMs, updates, mutant).log))
            ++tally.caught[mutant];
}

// The updates of a bot, each `low` to `high` ms long
WaitUpdates UpdatesOf(std::mt19937& rng, std::uint32_t low, std::uint32_t high)
{
    std::uniform_int_distribution<std::uint32_t> length(low, high);
    std::uniform_int_distribution<std::uint32_t> late(0, X::PollClock::MARGIN_MS);
    WaitUpdates updates;
    for (std::uint32_t at = 0; at <= WAIT_HORIZON_MS; at += length(rng))
        updates.push_back({at, late(rng)});
    return updates;
}

// A lone field order at its node: arrived 1.3 s before t0, at its point 0.7 s before, its last look 0.9 s before
WaitSim WaitBase(std::uint32_t t0)
{
    WaitSim s;
    s.run.order.word = QuestOrderWord::Field;
    s.run.order.node = NODE_A;
    s.run.order.minutes = 5.0f;
    s.run.startedAt = X::Stamp(t0 - 30000);
    s.run.arrivedAt = X::Stamp(t0 - 1300);
    s.run.pointAt = X::Stamp(t0 - 700);
    s.lastScan = X::Stamp(t0 - 900);
    return s;
}

// A pass-over of a survived flight, `ago` ms old, the flight's time over in `left` ms
void WaitRelook(WaitSim& s, std::uint32_t t0, std::uint32_t ago, std::uint32_t left)
{
    s.relookAt = X::Stamp(t0 - ago);
    s.relook = {7, 0};
    s.passed = {7, 0};
    s.stretch.open = true;
    s.stretch.startMs = t0 + left - AwarenessRules::ROW_SECONDS * 1000;
}

WaitSim WaitGenerated(std::mt19937& rng, std::uint32_t t0)
{
    auto const pick = [&rng](std::uint32_t lo, std::uint32_t hi)
    { return std::uniform_int_distribution<std::uint32_t>(lo, hi)(rng); };
    auto const chance = [&pick](std::uint32_t percent) { return pick(0, 99) < percent; };
    auto const ago = [t0](std::uint32_t ms) { return X::Stamp(t0 - ms); };
    WaitSim s;
    QuestOrderRun& run = s.run;
    run.order.word = chance(80) ? QuestOrderWord::Field : QuestOrderWord::HandIn;
    run.order.node = chance(60) ? NODE_A : 0;
    run.order.minutes = 0.1f + static_cast<float>(pick(0, 290)) / 100.0f;
    run.order.walkMinutes = static_cast<float>(pick(0, 200)) / 100.0f;
    run.order.stop = chance(10) ? QuestStopKind::Service : QuestStopKind::Quest;
    run.quick = chance(25);
    run.startedAt = ago(pick(20000, 120000));
    if (chance(85))
    {
        std::uint32_t const arrived = pick(0, 20000);
        run.arrivedAt = ago(arrived);
        if (X::HasPoint(run) && chance(70))
            run.pointAt = ago(pick(0, arrived));
        if (chance(40))
            run.lastFound = ago(pick(0, 30000));
        if (chance(20))
            X::NoteWait(run, OrderWaitKind::Group, t0 - pick(0, 30000));
        if (run.order.word == QuestOrderWord::HandIn && chance(50))
            run.lastCount = ago(pick(0, 20000));
        if (chance(50))
        {
            run.waitSpot = pick(1, 3);
            if (chance(70))
                run.placeAt = ago(pick(0, 8000));
        }
        if (chance(30))
        {
            run.wait.sitting = true;
            run.wait.satAt = ago(pick(0, 15000));
            run.wait.satQuiet = X::SitQuiet(run);
            run.sitMs = run.waitSpot ? pick(5000, 45000) : 0;
        }
        else
        {
            if (chance(20))
                run.stoodAt = ago(pick(0, 6000));
            if (chance(20))
                run.wait.satQuiet = X::SitQuiet(run);
        }
        if (chance(30))
        {
            run.emptyAt = ago(pick(0, 10000));
            if (chance(60))
            {
                run.wait.paidSince = ago(pick(0, 3000));
                run.wait.paidMs = pick(5000, 90000);
                if (chance(30))
                    run.respawnMs = run.wait.paidMs;
            }
        }
        if (chance(15))
            s.asideEnd = static_cast<std::int64_t>(WAIT_GAME_MS / 1000) + pick(1, 40);
    }
    else
    {
        run.pausedMs = pick(0, 10000);
        if (chance(50))
        {
            run.lastCount = ago(pick(0, 20000));
            run.pausedAtCount = pick(0, run.pausedMs);
        }
        if (chance(50))
        {
            run.closerAt = ago(pick(0, 30000));
            run.pausedAtCloser = pick(0, run.pausedMs);
        }
    }
    s.lastScan = chance(85) ? ago(pick(0, 2000)) : 0;
    if (chance(25))
        WaitRelook(s, t0, pick(0, 5000), chance(50) ? pick(0, 5000) : 200000);
    if (chance(30))
        s.spawnAt = X::Stamp(t0 + pick(0, 40000));
    if (chance(30))
    {
        s.giverUntil = WAIT_GAME_MS + pick(0, 40000) - 400;
        s.giverKeptMs = chance(50) ? X::GIVER_KEPT_MS : 0;
        s.giverAt = t0 - pick(0, 500);
    }
    s.group = chance(30);
    s.sitMs = pick(5000, 45000);
    s.walkMs = pick(1000, 6000);
    return s;
}

void PollClockCases()
{
    static_assert(X::AsideLeftMs(30) == 29000 && X::AsideLeftMs(1) == 0 && X::AsideLeftMs(-3) == 0);
    static_assert(X::GiverLeftMs(1500, 1000) == 500 && X::GiverLeftMs(1000, 1000) == 0 &&
                  X::GiverLeftMs(1000, 1499) == 0 && X::GiverLeftMs(1000, 1500) == X::NOT_DUE &&
                  X::GiverLeftMs(0, 1000) == X::NOT_DUE);
    // Updates of 100 ms and a step of 250 ms: the poll checks at 300, 600, 900 ms, not at 250, 500, 750
    auto const lands = [](std::uint32_t due)
    {
        X::PollClock clock;
        clock.Name(due, 250, 0xFFFFFF00u);
        for (std::uint32_t at = 100;; at += 100)
            if (clock.Tick(100, 0xFFFFFF00u + at))
                return at;
    };
    Check(lands(0) == 300 && lands(300) == 300 && lands(320) == 600 && lands(600) == 600 && lands(750) == 900,
          "order wait: a named check is the first poll check at or after its due, across the clock's wrap");
    // Logic cost LH18: a bot stood up in its sit is asked for at the poll's checks alone (NewRpgHelpers::
    // StoodInOrderWait): stood up 350 ms into a wait of 2 s, it looks at 600 ms, as the poll does
    X::PollClock clock;
    clock.Name(2000, 250, 0);
    std::uint32_t looks = 0;
    for (std::uint32_t at = 100; !looks && at <= 2000; at += 100)
        if (clock.Tick(100, at) || (clock.AtCheck() && at >= 350))
            looks = at;
    Check(looks == 600, "order wait: what stood the bot up is seen at the poll's next check");
}
}  // namespace

void OrderWaits(std::uint32_t seed)
{
    PollClockCases();
    WaitTally tally;
    std::mt19937 rng(seed ^ 0x4C473232u);
    std::vector<WaitUpdates> updates;
    for (auto const& [low, high] : {std::pair{50u, 50u}, {30u, 80u}, {40u, 120u}, {10u, WAIT_LONGEST_UPDATE_MS}})
        for (std::size_t stream = 0; stream < 4; ++stream)
            updates.push_back(UpdatesOf(rng, low, high));
    std::uint32_t const wrap = 0xFFFFFFFFu - 20000;
    std::size_t hands = 0;
    for (std::uint32_t const step : {250u, 337u, 450u})
        for (std::uint32_t const t0 : {1000000u, wrap})
        {
            auto const hand = [&](std::string const& name, auto&& shape)
            {
                WaitSim s = WaitBase(t0);
                shape(s);
                CompareWait(s, t0, step, updates[hands++ % updates.size()], name, tally);
            };
            hand("sit, move on, quiet",
                 [t0](WaitSim& s)
                 {
                     s.run.waitSpot = 1;
                     s.run.placeAt = X::Stamp(t0 - 400);
                 });
            hand("spawn", [t0](WaitSim& s) { s.spawnAt = X::Stamp(t0 + 9100); });
            hand("paid",
                 [t0](WaitSim& s)
                 {
                     s.run.emptyAt = X::Stamp(t0 - 600);
                     s.run.wait.paidSince = X::Stamp(t0 - 500);
                     s.run.wait.paidMs = 37300;
                 });
            hand("respawn past the stay",
                 [t0](WaitSim& s)
                 {
                     s.run.order.minutes = 0.5f;
                     s.run.emptyAt = X::Stamp(t0 - 600);
                     s.run.wait.paidSince = X::Stamp(t0 - 500);
                     s.run.wait.paidMs = 47100;
                     s.run.respawnMs = 47100;
                 });
            hand("stay", [](WaitSim& s) { s.run.order.minutes = 0.3f; });
            hand("service stop",
                 [](WaitSim& s)
                 {
                     s.run.order.stop = QuestStopKind::Service;
                     s.run.order.minutes = 0.4f;
                 });
            hand("at npcs",
                 [t0](WaitSim& s)
                 {
                     s.run.order.word = QuestOrderWord::HandIn;
                     s.run.order.node = 0;
                     s.run.order.minutes = 0.1f;
                     s.run.lastCount = X::Stamp(t0 - 3000);
                 });
            hand("walk",
                 [t0](WaitSim& s)
                 {
                     s.run.arrivedAt = 0;
                     s.run.pointAt = 0;
                     s.run.startedAt = X::Stamp(t0 - 10000);
                     s.run.pausedMs = 4000;
                     s.run.order.walkMinutes = 0.1f;
                     s.run.order.minutes = 0.1f;
                 });
            hand("relook", [t0](WaitSim& s) { WaitRelook(s, t0, 1700, 200000); });
            hand("relook dropped", [t0](WaitSim& s) { WaitRelook(s, t0, 300, 1300); });
            hand("aside", [](WaitSim& s) { s.asideEnd = static_cast<std::int64_t>(WAIT_GAME_MS / 1000) + 12; });
            hand("refused giver", [](WaitSim& s) { s.giverUntil = WAIT_GAME_MS + 7300; });
            hand("refused giver, kept answer",
                 [t0](WaitSim& s)
                 {
                     s.giverUntil = WAIT_GAME_MS + 7300;
                     s.giverKeptMs = X::GIVER_KEPT_MS;
                     s.giverAt = t0 - 100;
                 });
            hand("giver free since the last search",
                 [t0](WaitSim& s)
                 {
                     s.giverUntil = WAIT_GAME_MS - 50;
                     s.giverKeptMs = X::GIVER_KEPT_MS;
                     s.giverAt = t0 - 100;
                 });
            hand("group spot",
                 [t0](WaitSim& s)
                 {
                     s.group = true;
                     s.run.waitSpot = 1;
                     s.run.placeAt = X::Stamp(t0 - 1200);
                     s.run.wait.sitting = true;
                     s.run.wait.satAt = X::Stamp(t0 - 1100);
                     s.run.wait.satQuiet = X::SitQuiet(s.run);
                     s.run.sitMs = 17777;
                 });
            hand("stood by another", [t0](WaitSim& s) { s.run.stoodAt = X::Stamp(t0 - 1100); });
            hand("quick", [](WaitSim& s) { s.run.quick = true; });
        }
    for (std::size_t order = 0; order < 1500; ++order)
    {
        std::uint32_t const t0 = std::uniform_int_distribution<std::uint32_t>(0, 0xFFFFFFFFu)(rng);
        std::uint32_t const step = 250 + std::uniform_int_distribution<std::uint32_t>(0, 200)(rng);
        WaitSim const s = WaitGenerated(rng, t0);
        CompareWait(s, t0, step, updates[order % updates.size()], "generated " + std::to_string(order), tally);
    }
    Check(tally.same == tally.orders,
          "order wait: the named checks make the poll's decisions at the poll's times (first differing: " +
              tally.firstDiff + ")");
    Check(!tally.offPoll, "order wait: every named check falls on a poll check");
    Check(!tally.late, "order wait: a named check is the first poll check after SCAN_MS at the latest");
    for (std::size_t mutant = 0; mutant < WAIT_MUTANTS; ++mutant)
        Check(tally.caught[mutant] > 0,
              std::string("order wait: the mutant without the ") + WAIT_MUTANT_NAMES[mutant] + " decides otherwise");
    Check(tally.namedChecks < tally.pollChecks, "order wait: the named checks are fewer than the poll's");
    std::printf("order wait: %u orders (%u find a freed giver sooner), %llu poll checks, %llu named; mutants caught:",
                tally.orders, tally.giverSooner, static_cast<unsigned long long>(tally.pollChecks),
                static_cast<unsigned long long>(tally.namedChecks));
    for (std::size_t mutant = 0; mutant < WAIT_MUTANTS; ++mutant)
        std::printf(" %s %u", WAIT_MUTANT_NAMES[mutant], tally.caught[mutant]);
    std::printf("\n");
}

// Awareness-7 AZ13: the kinds of creatures an order's walks were given up at
void ShutByKinds()
{
    using namespace Planner::QuestFieldExec;
    QuestOrderRun run;
    for (std::uint32_t const creature : {5846u, 0u, 5844u, 5846u})
        NoteShutBy(run, creature);
    bool const each = run.shutBy == std::vector<std::uint32_t>{5846, 5844};
    for (std::uint32_t creature = 1; creature <= 2 * SHUT_KINDS_MAX; ++creature)
        NoteShutBy(run, creature);
    Check(each && run.shutBy.size() == SHUT_KINDS_MAX, "shut by: each kind once, none unknown, a bounded list");
}

int main(int argc, char** argv)
{
    RespawnWait();
    OwnWaits();
    std::uint32_t seed = DEFAULT_SEED;
    std::size_t show = NO_ORDER;
    if (argc > 1)
        seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    if (argc > 2)
        show = static_cast<std::size_t>(std::strtoul(argv[2], nullptr, 10));
    std::printf("quest-field-exec selftest (replay: <seed> [order to trace])\n");
    GeneratedOrders(seed, show);
    NodeMembers();
    SeenTargets();
    FightOwner();
    FieldAbove();
    FieldTwo();
    FieldDry();
    QuickOrder();
    ServiceWait();
    ReadyAtStart();
    HandIns();
    WayCases();
    Bounds();
    SwitchRules();
    NpcOrders();
    EnderWalks(seed);
    FieldEnder();
    RefusedTakeCases();
    StallRows(seed);
    ShareAndAmounts();
    StandBounds();
    WalkWhileClosing(seed);
    ActingWalk();
    HandInLeftLog();
    SitOut();
    WaitPlaces();
    ArrivalEndsEnderSkips();
    ArrivalAndAim();
    PickByWorth();
    SeenEmpty(seed);
    SpotWalk(seed);
    SpotTrips();
    SpotNext(seed);
    SpotEmptyLook(seed);
    ExploreTriggers();
    ClosedNeeds();
    HelpOrders();
    TripYields();
    TripOfTarget();
    TripStall();
    OrderWaits(seed);
    ShutByKinds();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
