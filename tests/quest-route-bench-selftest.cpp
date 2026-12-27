/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The planner's cost bench (questing-2 QS21, QS24d; decision QS.17): the node route's GoalRoute::Build over bot
// states, timed part by part (NodeRoute::Meter and the needs' timer) with the loop counts that explain the time,
// printed per log size (about 10, 40 and 100 held quests). The quest index and the node targets are built from a
// fixture as the workers build them (QuestIndex::Build, QuestExec::MarkRefusals, ClassQuests::JoinInto;
// NodeTargets::Build, refused as the server refuses a dataset of another graph); each step's search is a NodeSearch
// over the given travel graph, as the planner job's.
//   quest-route-bench-selftest <repo> <dbc> <graph> [--fixture <file> --states <file>] [--repeats N] [--seed S]
//                              [--per-state <file>] [--switch <arm>]... [--tie <margin>] [--draw <margin>]...
//                              [--firsts N] [--depth live]
//                              [--bots N] [--groups N] [--index <file>]
// --index writes the built index's objectives and use rules, one line each, sorted by quest id (two files compare
// with a plain diff), and runs no state. <graph> is a folder of graph update files (TravelGraphSql::Load).
// Without --fixture and --states: a generated gather,
// node rows over the given graph's nodes and generated logs (the manifest's run). The checks: the fixture's serializer
// lists every member of its structs and reads back what it wrote; the plan is the same with and without a meter; a
// timer gets each part once per build; the leaf parts (needs, search, list, offers, choose) sum to the route's time
// (this bench's own clock around the call) within a tenth; on round 4's states (states-round4.tsv) the plan finishes
// quest 15 and hands it in first, and no level 4 state goes to Goldshire first. --fixture is
// `playerbots planner benchfixture`'s file; --states a TSV:
//   bot level race class map x y z quests rewarded [money [upgrades [under_way [gear_lag]]]]
// quests: id:status:c1:c2:c3:c4 joined by ',' (status as character_queststatus: 1 complete, 3 incomplete, 5 failed;
// c1-c4 its mobcount1-4); rewarded: ids joined by ','; '-' for none. Lines starting with '#' and the header are
// skipped. questing-3 QT27a: money in copper (Snapshot::money); upgrades quest:tenths joined by ','
// (Snapshot::upgrades, the tenths of a weighted level FillUpgrades would give, strength SG9); '-' or a missing column
// for none. gear_lag: the bot's gear lag in levels (Snapshot::strength), which decides whether upgrades count double
// (SG.5); a missing column or '-': 0, not behind. questing-3 QT36b:
// under_way the stop the bot is walking to as word:node (field or hand_in; '-' or a missing column for none): a state
// with one is built once more with QT.25's key (NodeRoute::Ask::underWay; live since QT37), printed per state
// with the stop under way's value as a share of the best choice and the verdict (UnderWayVerdict). --per-state writes
// one TSV line per state: its route at the default depth (stops, worth, minutes, the orders) and its build time (mean
// and worst of the repeats). questing-3 QT33: then at_hand (1: a hand-in at hand was the first stop, no comparison) and
// compared, the whole routes compared for the first stop (NodeRoute::ComparedRoutes) as their worth at the common
// time joined by ',', the taken one marked '*' ('-' for none). questing-3 QT36b: then tie (the route's tie word), and
// for a state with a stop under way under_way, uw_share, key_first (word:node), key_per_min, key_tie and key_verdict
// ('-' for a state without). Planner-3 PV8: then routes (each compared route as word:node>next>next2:worth at the
// common time:worth:minutes:worth per minute over its whole length:the same with the walk to the near work added when
// the route visits no stop at its node, the taken one marked '*'), near_work (the first step's field choice with the
// shortest walk as node:yards, '-' for none) and pv8 (the hand-in out-and-back's class, Pv8 below). --switch varies
// one rough figure of the route's price
// over the error it may have (Switch below; repeatable); with a switch the round 4 marks are printed, not checked.
// With the far lane each state is built the old way of logic cost LH22's two repairs too and the whole plans compared;
// --switch mutant-hand-ins (the far hand-ins' searches not asked for the far place) must make them differ.
// --tie sets the tie's margin (NodeRoute::Ask::tieMargin), a share of the best (0.1 for 10 %; 0: the larger figure by
// any margin), at the first stop's choice and the whole routes' comparison; it counts as a switch. Without it the
// route's own margin (NodeRoute::TIE_MARGIN, questing-3 QT34) holds. questing-3 QT2b: --far N builds with N far places
// (GoalRoute::Depth::farPlaces; not a switch, the near route is today's and round 4's marks are checked): each state's
// near route is built once more without them and must be the same, stop by stop; --per-state's last column far lists
// the far places as node:map:zone:zone_rank:trip:stops:worth:minutes:per_min joined by ';' ('-' for none), and the
// print gives per far place its trip, its route's worth per minute, its zone's rank among the far zones by their
// nearest candidate's trip (a candidate's zone is that of the quest with the most of its worth,
// QuestRecord::zoneOrSort) and how often its route is the best far route. Logic cost LH21: --depth live builds as the
// planner job does (GoalRoute::Builder): LIVE_FAR_PLACES far places picked by the nodes' zones with the first numbers,
// the zone draw and the nodes' areas; each state stands in its nearest node's zone, has seen no zone and has no traits
// (the states' columns hold neither), and no zone draw of a crowding pass is read. questing-4 QU38: worths and
// per-minute figures count quests (a yellow quest 1), not XP. questing-4 QU48 (QU.36): --draw M (repeatable; above 0
// and below 1) builds each state once more for each of --bots N guids (20 unless given: the state's guid and the ones
// after it) without a draw and with the draw at margin M (GoalRoute::Depth::drawMargin; the state's zone is its nearest
// graph node's, NodeZones). Per state and arm it prints the different first stops among the guids and the most taken
// one's share; per arm the states split, the routes changed, the worth they have earned at the common time (the shorter
// of the two routes' minutes) against the same guid's route without the draw, and the mean and worst microseconds per
// route. Not a switch: the plain route and round 4's marks stay. groups-guilds WS2a: --groups N builds up to N quest
// groups of 2 to 4 recorded states of one map, zone (the nearest graph node's, NodeZones), side and level band (a gap
// of at most 4) by GroupRoute::Build, beside each member's own route: per group the shared route, each member's worth
// per minute shared and alone, the far route's place, the build time per member beside the single build's, and the
// stays counted twice (one quest's kill objective in two needs of different members), and (WS3a) the elite and group
// quests the party's fight strength lists and those it is offered with their missing members. It also checks that a
// group of one is the bot's own route on every state. WS18c: it also prints the one rule's joins and stays on pairs by
// the quests both hold (no shared objective, kills, items, both), on the same pairs with a danger entry at the shared
// plan's first kill stop, and on groups by size

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "ClassQuestJoin.h"
#include "GoalRoute.h"
#include "GroupRoute.h"
#include "NodeZones.h"
#include "PlannerRouteCost.h"
#include "PortalGateFiles.h"
#include "QuestBenchFixture.h"
#include "QuestExecRules.h"
#include "QuestGroupRules.h"
#include "QuestTakeFixture.h"
#include "RouteRules.h"
#include "TravelGraphSql.h"

using namespace Planner;
using Meter = NodeRoute::Meter;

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
        std::printf("FAIL: %s\n", what.c_str());
    }
}

constexpr std::uint32_t DEFAULT_SEED = 20261129;
constexpr std::uint32_t SIZES[] = {10, 40, 100};  // the log sizes printed; a state joins the nearest
constexpr std::size_t SIZE_COUNT = std::size(SIZES);
constexpr std::size_t GENERATED_PER_SIZE = 20;
constexpr int GENERATED_REPEATS = 2;
constexpr int FIXTURE_REPEATS = 5;
constexpr double PARTS_SLACK = 0.1;  // the leaf parts sum to the route's time within a tenth
constexpr std::uint32_t QUEST_STATUS_COMPLETE = 1;
constexpr std::uint32_t QUEST_STATUS_FAILED = 5;
constexpr std::uint32_t SLOT_FAIL = 0x02;             // QUEST_STATE_FAIL in the log slot's state
constexpr std::size_t PART_COUNT = 1 + Meter::PARTS;  // the needs, then the meter's search, list, offers and choose
constexpr std::size_t STOP_COUNTS = 6;                // routes of 0 to 5 stops, the last also more
constexpr float NODE_REACH_YARDS = 100.0f;            // the generated node rows: every node this near holds a target
constexpr float NODE_FALLBACK_YARDS = 200.0f;         // else the nearest this near
// Round 4's states (states-round4.tsv), which the plan is checked on (questing-3 QT27b, QT28)
constexpr std::uint64_t ROUND4_FIRST = 9900001;
constexpr std::uint64_t ROUND4_KOBOLDS_LAST = 9900006;  // quest 15 at 6 of 8
constexpr std::uint64_t ROUND4_LEVEL4_LAST = 9900007;
constexpr std::uint32_t ROUND4_QUEST = 15;
constexpr float GOLDSHIRE_X = -9465.0f;
constexpr float GOLDSHIRE_Y = 62.0f;
constexpr float GOLDSHIRE_YARDS = 300.0f;
constexpr std::uint32_t NORTHREND_MAP = 571;  // questing-3 QT2b: its far places are counted by kind (sealed)
constexpr std::size_t FAR_RANKS = 4;          // a far place's zone: the nearest far zone, 2nd or 3rd, later, none
// questing-3 QT36b: the prototype's print; the verdicts say why the key kept the stop under way or not
constexpr std::size_t UNDER_WAY_LAST_WORD = static_cast<std::size_t>(NodeRoute::TieWord::COUNT) - 1;
enum class UnderWayVerdict : std::uint8_t
{
    Already,      // the route without the key begins with it
    Kept,         // the key keeps it
    AtHand,       // work at hand comes first (the tie is not asked)
    NoOffer,      // it is no choice: nothing of the log is there now, or it lies beyond the search's bound
    BelowMargin,  // its value is below the best choice's by more than the margin
    RouteBeyond,  // its whole route earned less than the best route by more than the margin
    COUNT
};
constexpr std::size_t UNDER_WAY_VERDICTS = static_cast<std::size_t>(UnderWayVerdict::COUNT);
constexpr std::size_t DRAW_BOTS = 20;  // questing-4 QU48: the guids per state with --draw
constexpr std::array<char const*, UNDER_WAY_VERDICTS> UNDER_WAY_VERDICT_NAMES{
    "already", "kept", "at_hand", "no_offer", "below_margin", "route_beyond"};

// --- The serializer's completeness: a struct's members counted by aggregate initialisation, its list's by a visitor

struct Any
{
    template <typename T>
    operator T() const;
};

template <typename T, typename... A>
constexpr std::size_t Members()
{
    if constexpr (requires { T{std::declval<A>()..., Any{}}; })
        return Members<T, A..., Any>();
    else
        return sizeof...(A);
}

struct Counter
{
    std::size_t fields{0};

    template <typename... T>
    void operator()(T const&...)
    {
        fields += sizeof...(T);
    }
};

template <typename T>
void Listed(char const* name)
{
    Counter counter;
    T const value{};
    BenchFixture::Fields(counter, value);
    std::size_t const members = Members<T>();
    Check(counter.fields == members, std::string("fixture list of ") + name + " names " +
                                         std::to_string(counter.fields) + " of " + std::to_string(members) +
                                         " members");
}

void Completeness()
{
    Listed<QuestPlace>("QuestPlace");
    Listed<AreaPoint>("AreaPoint");
    Listed<TalkCredit>("TalkCredit");
    Listed<QuestObjective>("QuestObjective");
    Listed<QuestRecord>("QuestRecord");
    Listed<QuestRelation>("QuestRelation");
    Listed<TargetSpawn>("TargetSpawn");
    Listed<PoiInput>("PoiInput");
    Listed<TriggerInput>("TriggerInput");
    Listed<UseEntry>("UseEntry");
    Listed<UseSpell>("UseSpell");
    Listed<UseItem>("UseItem");
    Listed<SpellHit>("SpellHit");
    Listed<CreatorObject>("CreatorObject");
    Listed<UseTransform>("UseTransform");
    Listed<KillCreditSource>("KillCreditSource");
    Listed<QuestUseGather>("QuestUseGather");
    Listed<LootRow>("LootRow");
    Listed<LootOwner>("LootOwner");
    Listed<SourceSpawn>("SourceSpawn");
    Listed<SourceGather>("SourceGather");
    Listed<QuestGather>("QuestGather");
    Listed<FieldSpawn>("FieldSpawn");
    Listed<NodeTargetBuildRow>("NodeTargetBuildRow");
    Listed<NodeTargetRow>("NodeTargetRow");
    Listed<QuestBring>("QuestBring");
    Listed<BringFact>("BringFact");
    Listed<MakePart>("MakePart");
    Listed<MakeFact>("MakeFact");
    Listed<SellFact>("SellFact");
    Listed<HandBring>("HandBring");
    Listed<QuestCall>("QuestCall");
    Listed<QuestAct>("QuestAct");
    Listed<ActPlace>("ActPlace");
    Listed<ActRow>("ActRow");
    Listed<QuestActFact>("QuestActFact");
}

// --- A generated world on Elwynn's ground (map 0), so the shipped graph's searches find ways

struct Gen
{
    std::mt19937 random;

    int Int(int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); }
    float Real(float low, float high) { return std::uniform_real_distribution<float>(low, high)(random); }
    bool Chance(float p) { return Real(0.0f, 1.0f) < p; }
};

constexpr std::uint32_t MAP = 0;
constexpr float BOX_X_LOW = -9800.0f;
constexpr float BOX_X_HIGH = -8800.0f;
constexpr float BOX_Y_LOW = -600.0f;
constexpr float BOX_Y_HIGH = 400.0f;
constexpr float GROUND_Z = 60.0f;
constexpr std::uint32_t QUESTS = 160;
constexpr std::uint32_t FIRST_QUEST = 1000;
constexpr std::uint32_t CREATURES = 40;
constexpr std::uint32_t FIRST_CREATURE = 100;
constexpr std::uint32_t OBJECTS = 10;
constexpr std::uint32_t FIRST_OBJECT = 500;
constexpr std::uint32_t NPCS = 12;
constexpr std::uint32_t FIRST_NPC = 900;
constexpr std::uint32_t ITEMS = 20;
constexpr std::uint32_t FIRST_ITEM = 2000;

// The node rows over the given graph as the hub's dataset tool makes them, by straight yards: each field spawn, area
// trigger and floored POI point is a member of every node of the map within the reach, or of the nearest within the
// fallback. The build row names the graph's node count, so the targets are not refused
void GenerateNodeRows(BenchFixture::Fixture& fixture, TravelGraph const& graph)
{
    std::vector<std::uint32_t> onMap;
    for (std::uint32_t index = 0; index < graph.NodeCount(); ++index)
        if (graph.GetNode(index).mapId == MAP)
            onMap.push_back(index);
    std::array<std::uint32_t, NODE_TARGET_KINDS> byKind{};
    auto const row =
        [&fixture, &byKind](TravelGraphNode const& node, NodeTargetKind kind, std::uint64_t key, float yards)
    {
        fixture.nodeRows.push_back(
            {node.id, static_cast<std::uint8_t>(kind), key, static_cast<std::uint16_t>(std::lround(yards))});
        ++byKind[static_cast<std::size_t>(kind)];
    };
    auto const add = [&](NodeTargetKind kind, std::uint64_t key, float x, float y)
    {
        std::uint32_t nearest = TravelGraph::NO_NODE;
        float nearestYards = NODE_FALLBACK_YARDS;
        bool any = false;
        for (std::uint32_t const index : onMap)
        {
            TravelGraphNode const& node = graph.GetNode(index);
            float const yards = std::hypot(node.x - x, node.y - y);
            if (yards <= NODE_REACH_YARDS)
            {
                row(node, kind, key, yards);
                any = true;
            }
            else if (yards < nearestYards)
            {
                nearest = index;
                nearestYards = yards;
            }
        }
        if (!any && nearest != TravelGraph::NO_NODE)
            row(graph.GetNode(nearest), kind, key, nearestYards);
    };
    for (FieldSpawn const& spawn : fixture.fieldSpawns)
        add(NodeKindOf(spawn.kind), spawn.guid, spawn.x, spawn.y);
    for (TriggerInput const& trigger : fixture.gather.triggers)
        add(NodeTargetKind::AreaTrigger, trigger.triggerId, trigger.x, trigger.y);
    for (PoiInput const& poi : fixture.gather.pois)
        for (std::uint32_t point = 0; point < poi.points.size(); ++point)
            if (point < poi.floors.size() && !std::isnan(poi.floors[point]))
                add(NodeTargetKind::Floor, FloorKey(poi.questId, poi.poiId, point), poi.points[point].first,
                    poi.points[point].second);
    NodeTargetBuildRow& build = fixture.nodeBuild;
    build.build = "generated";
    build.navmesh = "-";
    build.graphTag = graph.RoundName();
    build.graphNodes = static_cast<std::uint32_t>(graph.NodeCount());
    build.worldFingerprint = "-";
    build.reachYards = static_cast<std::uint16_t>(NODE_REACH_YARDS);
    build.rowCount = static_cast<std::uint32_t>(fixture.nodeRows.size());
    build.creatureRows = byKind[static_cast<std::size_t>(NodeTargetKind::Creature)];
    build.objectRows = byKind[static_cast<std::size_t>(NodeTargetKind::Object)];
    build.areatriggerRows = byKind[static_cast<std::size_t>(NodeTargetKind::AreaTrigger)];
    build.floorRows = byKind[static_cast<std::size_t>(NodeTargetKind::Floor)];
}

BenchFixture::Fixture Generate(Gen& gen, TravelGraph const& graph)
{
    BenchFixture::Fixture fixture;
    QuestGather& gather = fixture.gather;
    auto const point = [&gen](float& x, float& y)
    {
        x = gen.Real(BOX_X_LOW, BOX_X_HIGH);
        y = gen.Real(BOX_Y_LOW, BOX_Y_HIGH);
    };
    auto const field = [&fixture](FieldKind kind, std::uint32_t entry, float x, float y)
    {
        FieldSpawn spawn;
        spawn.kind = kind;
        spawn.entry = entry;
        spawn.mapId = MAP;
        spawn.x = x;
        spawn.y = y;
        spawn.z = GROUND_Z;
        spawn.respawnSecs = 300;
        spawn.guid = static_cast<std::uint32_t>(fixture.fieldSpawns.size() + 1);
        fixture.fieldSpawns.push_back(spawn);
    };
    for (std::uint32_t npc = 0; npc < NPCS; ++npc)
    {
        QuestPlace place;
        place.mapId = MAP;
        point(place.x, place.y);
        place.z = GROUND_Z;
        place.entry = FIRST_NPC + npc;
        place.zoneId = 12;
        place.areaId = 12;
        gather.places.push_back(place);
        field(FieldKind::Creature, place.entry, place.x, place.y);
    }
    for (std::uint32_t at = 0; at < CREATURES + OBJECTS; ++at)
    {
        bool const object = at >= CREATURES;
        std::uint32_t const entry = object ? FIRST_OBJECT + at - CREATURES : FIRST_CREATURE + at;
        float cx = 0.0f;
        float cy = 0.0f;
        point(cx, cy);
        for (int s = gen.Int(3, 8); s > 0; --s)
        {
            float const x = cx + gen.Real(-60.0f, 60.0f);
            float const y = cy + gen.Real(-60.0f, 60.0f);
            gather.targets.push_back({entry, object, MAP, x, y, GROUND_Z});
            field(object ? FieldKind::Object : FieldKind::Creature, entry, x, y);
            if (!object)
            {
                SourceSpawn spawn;
                spawn.entry = entry;
                spawn.mapId = MAP;
                spawn.x = x;
                spawn.y = y;
                spawn.z = GROUND_Z;
                gather.sources.spawns.push_back(spawn);
            }
        }
        if (!object)
            gather.sources.owners.push_back({SourceKind::Corpse, entry, entry});
    }
    for (std::uint32_t item = 0; item < ITEMS; ++item)
    {
        LootRow row;
        row.lootId = FIRST_CREATURE + static_cast<std::uint32_t>(gen.Int(0, CREATURES - 1));
        row.item = FIRST_ITEM + item;
        row.chance = gen.Real(20.0f, 90.0f);
        row.questRequired = gen.Chance(0.5f);
        gather.sources.tables[static_cast<std::size_t>(SourceKind::Corpse)].push_back(row);
    }
    for (std::uint32_t q = 0; q < QUESTS; ++q)
    {
        QuestRecord quest;
        quest.id = FIRST_QUEST + q;
        quest.minLevel = static_cast<std::uint32_t>(gen.Int(1, 15));
        quest.level = static_cast<std::int32_t>(quest.minLevel) + gen.Int(0, 4);
        quest.xpBase = static_cast<std::uint32_t>(gen.Int(100, 2000));
        quest.copperReward = gen.Int(0, 3000);
        for (int j = gen.Int(1, 3); j > 0; --j)
        {
            QuestObjective objective;
            int const roll = gen.Int(0, 9);
            std::int32_t const slot = static_cast<std::int32_t>(quest.objectives.size());
            if (roll < 5)
            {
                objective.kind = ObjectiveKind::Kill;
                objective.target = FIRST_CREATURE + static_cast<std::uint32_t>(gen.Int(0, CREATURES - 1));
                objective.poiIndex = slot;
            }
            else if (roll < 7)
            {
                objective.kind = ObjectiveKind::Object;
                objective.target = FIRST_OBJECT + static_cast<std::uint32_t>(gen.Int(0, OBJECTS - 1));
                objective.poiIndex = slot;
            }
            else
            {
                objective.kind = ObjectiveKind::Item;
                objective.target = FIRST_ITEM + static_cast<std::uint32_t>(gen.Int(0, ITEMS - 1));
                objective.poiIndex = POI_FIRST_ITEM + slot;
            }
            objective.count = static_cast<std::uint32_t>(gen.Int(1, 10));
            quest.objectives.push_back(objective);
        }
        gather.relations.push_back(
            {quest.id, FIRST_NPC + static_cast<std::uint32_t>(gen.Int(0, NPCS - 1)), false, false});
        gather.relations.push_back(
            {quest.id, FIRST_NPC + static_cast<std::uint32_t>(gen.Int(0, NPCS - 1)), false, true});
        gather.quests.push_back(std::move(quest));
    }
    // Rows the route never reads, so the roundtrip covers every list and odd values
    gather.quests[1].impossible = "other";
    gather.quests[2].prevAny = {-3, 1001};
    gather.quests[3].refused = {1, 0};
    gather.quests[4].worldState = true;
    gather.quests[5].objectives[0].talk = {TalkHow::Select, 2871, 2, 1, 77, {{2870, 1}}};
    gather.pois.push_back({FIRST_QUEST, 0, MAP, {{-9500.0f, 0.0f}, {-9400.0f, 50.0f}}, {GROUND_Z, NO_FLOOR}, 7});
    gather.triggers.push_back({FIRST_QUEST + 6, 88, MAP, -9300.0f, 10.0f, GROUND_Z, 15.0f});
    UseSpell spell;
    spell.spellId = 12345;
    spell.named = {{FIRST_CREATURE, false, true}};
    spell.reagents = {{FIRST_ITEM, 2}};
    spell.rangeYards = 30.0f;
    gather.uses.spells.push_back(spell);
    gather.uses.items.push_back({FIRST_QUEST + 7, FIRST_ITEM + 1, 12345, {FIRST_OBJECT}});
    gather.uses.hits.push_back({FIRST_CREATURE + 1, 12345});
    gather.uses.creators.push_back({FIRST_OBJECT + 1, FIRST_CREATURE + 2});
    gather.uses.transforms.push_back({FIRST_CREATURE + 3, 12345, FIRST_CREATURE + 4});
    gather.uses.killCredits.push_back({FIRST_CREATURE + 5, FIRST_CREATURE + 6});
    LootRow reference;
    reference.lootId = 50000;
    reference.item = FIRST_ITEM + 3;
    reference.chance = 10.0f;
    gather.sources.references.push_back(reference);
    gather.unresolved = 3;
    AreaPoint area;  // an objective area's trigger and floor keys (format 3)
    area.mapId = MAP;
    area.x = -9300.0f;
    area.y = 10.0f;
    area.z = GROUND_Z;
    area.radius = 15.0f;
    area.points = 1;
    area.trigger = 88;
    area.floors = {FloorKey(FIRST_QUEST, 7, 0), FloorKey(FIRST_QUEST, 7, 1)};
    gather.quests[6].objectives[0].areas.push_back(area);
    GenerateNodeRows(fixture, graph);
    return fixture;
}

// --- The world as the workers build it

struct World
{
    QuestIndex index;
    NodeTargets nodes;
};

World Built(BenchFixture::Fixture fixture)
{
    World world{QuestIndex::Build(std::move(fixture.gather)),
                NodeTargets::Build(std::move(fixture.nodeBuild), fixture.nodeRows, fixture.fieldSpawns)};
    QuestExec::MarkRefusals(world.index.quests);
    ClassQuests::JoinInto(world.index);
    return world;
}

// --- --index: the listing two builds of the index are compared by (questing-coverage WQC12a)

std::string Numbers(std::vector<std::uint32_t> const& values)
{
    std::string text;
    for (std::uint32_t const value : values)
        text += (text.empty() ? "" : ",") + std::to_string(value);
    return "[" + text + "]";
}

// Sorted: areas of equal size may change places between two gathers
std::string Areas(std::vector<AreaPoint> const& areas)
{
    std::vector<std::string> parts;
    for (AreaPoint const& area : areas)
        parts.push_back(std::to_string(area.mapId) + ":" + std::to_string(std::lround(area.x)) + "," +
                        std::to_string(std::lround(area.y)) + " r=" + std::to_string(std::lround(area.radius)) +
                        " points=" + std::to_string(area.points) + " need=" + std::to_string(area.need) +
                        " notTeams=" + std::to_string(area.notTeams) + " floors=" + std::to_string(area.floors.size()) +
                        (area.rank ? " rank=" + std::to_string(area.rank) : ""));
    std::sort(parts.begin(), parts.end());
    std::string text;
    for (std::string const& part : parts)
        text += " {" + part + "}";
    return std::to_string(areas.size()) + text;
}

void ObjectiveLine(std::ostream& out, QuestIndex const& index, std::uint32_t quest, std::string const& slot,
                   QuestObjective const& objective)
{
    out << quest << ' ' << slot << ' ' << ObjectiveName(objective.kind) << " target=" << objective.target
        << " count=" << objective.count << " given=" << objective.given
        << " from=" << PlaceFromName(objective.placeFrom) << " polygon=" << objective.polygon
        << " use=" << int(objective.use) << " useKind=" << int(objective.useKind) << " brings=" << int(objective.brings)
        << " needs=" << objective.needs << " trade=" << objective.trade << " partner=" << objective.partner
        << " bring=" << int(objective.bring.how) << Numbers(objective.bring.entries)
        << " act=" << int(objective.act.how) << Numbers(objective.act.entries) << " talk=" << int(objective.talk.how)
        << ':' << objective.talk.creature << " seek=" << Numbers(objective.seek)
        << " seekObjects=" << Numbers(objective.seekObjects);
    if (objective.kind == ObjectiveKind::Item)
    {
        std::uint32_t sources = 0;
        std::uint64_t spawns = 0;
        for (ItemSource const& source : index.SourcesOf(objective.target))
            if (PlaceSource(source))
            {
                ++sources;
                spawns += source.spawns;
            }
        out << " sourceKinds=" << int(objective.sourceKinds) << " sources=" << sources << " spawns=" << spawns;
    }
    out << " areas=" << Areas(objective.areas) << '\n';
}

// A new field of a quest, an objective or a rule goes at the end of its line's writer
bool WriteIndex(std::filesystem::path const& path, QuestIndex const& index)
{
    std::ofstream out(path, std::ios::binary);
    for (QuestRecord const& quest : index.quests)
    {
        out << quest.id << " quest refused=" << int(quest.refused[0]) << ',' << int(quest.refused[1])
            << " impossible=" << quest.impossible << '\n';
        for (std::size_t i = 0; i < quest.objectives.size(); ++i)
            ObjectiveLine(out, index, quest.id, "obj" + std::to_string(i), quest.objectives[i]);
        if (quest.eventUse.use != UseHow::None)
            ObjectiveLine(out, index, quest.id, "event", quest.eventUse);
        std::vector<std::string> rules;
        for (auto [rule, last] = index.uses.RulesFor(quest.id); rule != last; ++rule)
        {
            UseSpell const* spell = index.uses.Spell(rule->spellId);
            std::ostringstream line;
            line << quest.id << " rule obj="
                 << (rule->objective == USE_COMPLETES_QUEST ? std::string("quest") : std::to_string(rule->objective))
                 << " step=" << int(rule->step) << " kind=" << UseKindName(rule->kind) << " item=" << rule->itemId
                 << " spell=" << rule->spellId << " entries=" << Numbers(rule->entries) << " credits=" << rule->credits
                 << " brings=" << int(rule->brings) << " mustBeDead=" << rule->mustBeDead << " focus=" << rule->focusId
                 << " atFocus=" << rule->standAtFocus << " range=" << std::lround(rule->rangeYards)
                 << " classSpell=" << rule->classSpell << " waitMs=" << rule->waitMs
                 << " weakPct=" << int(spell ? spell->weakPct : 0) << " follows=" << rule->follows;
            rules.push_back(line.str());
        }
        std::sort(rules.begin(), rules.end());
        for (std::string const& line : rules)
            out << line << '\n';
    }
    return static_cast<bool>(out.flush());
}

void Roundtrip(BenchFixture::Fixture const& fixture)
{
    std::string const bytes = BenchFixture::Write(fixture);
    BenchFixture::Fixture read;
    std::string error;
    bool const ok = BenchFixture::Read(bytes, read, error);
    Check(ok, "the fixture reads back: " + error);
    Check(BenchFixture::Write(read) == bytes, "the fixture read writes the same bytes");
    BenchFixture::Fixture cut;
    Check(!BenchFixture::Read(std::string_view(bytes).substr(0, bytes.size() - 1), cut, error),
          "a cut fixture is refused");
    std::string longer = bytes + "x";
    Check(!BenchFixture::Read(longer, cut, error), "a fixture with bytes past its end is refused");
    std::string other = bytes;
    other[4] = static_cast<char>(other[4] + 1);
    Check(!BenchFixture::Read(other, cut, error), "a fixture of another format is refused");
    Check(read.gather.pois.size() == 1 && read.gather.pois[0].floors.size() == 2 &&
              std::isnan(read.gather.pois[0].floors[1]) && read.gather.quests[1].impossible == "other" &&
              read.gather.quests[5].objectives[0].talk.creature == 77 &&
              read.gather.quests[5].objectives[0].talk.way == fixture.gather.quests[5].objectives[0].talk.way,
          "the fixture keeps a NaN floor, a string and a nested member");
    std::vector<AreaPoint> const& areas = read.gather.quests[6].objectives[0].areas;
    Check(areas.size() == 1 && areas[0].trigger == 88 &&
              areas[0].floors == fixture.gather.quests[6].objectives[0].areas[0].floors,
          "the fixture keeps an objective area's trigger and floor keys");
    Check(!read.nodeRows.empty() && read.nodeRows.size() == fixture.nodeRows.size() &&
              read.nodeBuild.graphNodes == fixture.nodeBuild.graphNodes && read.nodeBuild.build == "generated",
          "the fixture keeps the node targets' build row and rows (" + std::to_string(read.nodeRows.size()) + ")");
    World const a = Built(fixture);
    World const b = Built(read);
    Check(a.index.stats.quests == b.index.stats.quests && a.index.stats.places == b.index.stats.places &&
              a.index.stats.objectives == b.index.stats.objectives && a.index.stats.camps == b.index.stats.camps &&
              a.nodes.Stats().nodes == b.nodes.Stats().nodes && a.nodes.Stats().members == b.nodes.Stats().members &&
              a.nodes.Stats().supplies == b.nodes.Stats().supplies,
          "the index and the node targets built from the read fixture are the written one's");
}

// --- Bot states

struct State
{
    Snapshot bot;
    std::size_t size{0};  // into SIZES
    UnderWay underWay{};  // questing-3 QT36b: node 0 for none
};

std::uint8_t TeamOf(std::uint8_t race)
{
    return (race >= 1 && race <= 32 && (SIDE_RACE_MASKS[0] & (1u << (race - 1)))) ? 0 : 1;
}

std::size_t SizeOf(std::size_t held)
{
    std::size_t best = 0;
    for (std::size_t i = 1; i < SIZE_COUNT; ++i)
        if (std::llabs(static_cast<long long>(held) - SIZES[i]) <
            std::llabs(static_cast<long long>(held) - SIZES[best]))
            best = i;
    return best;
}

Snapshot BotAt(std::uint64_t guid, std::uint8_t level, std::uint8_t race, std::uint8_t cls, Place const& at)
{
    Snapshot bot;
    bot.bot = guid;
    bot.level = level;
    bot.race = race;
    bot.cls = cls;
    bot.team = TeamOf(race);
    bot.position = at;
    bot.noLogLimit = true;
    bot.route.position = {at.map, at.x, at.y, at.z};
    bot.route.team = bot.team;
    bot.route.level = level;
    bot.route.allowTransport = true;
    return bot;
}

std::vector<State> GeneratedStates(Gen& gen, QuestIndex const& index)
{
    std::vector<State> states;
    std::uint64_t guid = 1;
    for (std::size_t size = 0; size < SIZE_COUNT; ++size)
        for (std::size_t n = 0; n < GENERATED_PER_SIZE; ++n)
        {
            Place const at{MAP, gen.Real(BOX_X_LOW, BOX_X_HIGH), gen.Real(BOX_Y_LOW, BOX_Y_HIGH), GROUND_Z};
            State state{BotAt(guid++, static_cast<std::uint8_t>(gen.Int(8, 20)), 1, 1, at), size};
            std::vector<std::uint32_t> ids;
            for (QuestRecord const& quest : index.quests)
                ids.push_back(quest.id);
            std::shuffle(ids.begin(), ids.end(), gen.random);
            ids.resize(std::min<std::size_t>(ids.size(), SIZES[size]));
            for (std::uint32_t const id : ids)
            {
                QuestSlot slot;
                slot.quest = id;
                slot.state = gen.Chance(0.25f) ? QuestPlan::SLOT_COMPLETE : 0;
                for (std::uint16_t& counter : slot.counters)
                    counter = static_cast<std::uint16_t>(gen.Int(0, 3));
                state.bot.quests.push_back(slot);
            }
            states.push_back(std::move(state));
        }
    return states;
}

std::vector<std::string> Split(std::string const& text, char by)
{
    std::vector<std::string> parts;
    std::string part;
    std::istringstream in(text);
    while (std::getline(in, part, by))
        parts.push_back(part);
    return parts;
}

bool ReadStates(std::filesystem::path const& path, std::vector<State>& states, std::string& error)
{
    std::ifstream file(path);
    if (!file)
    {
        error = "cannot open " + path.string();
        return false;
    }
    std::string line;
    std::size_t number = 0;
    while (std::getline(file, line))
    {
        ++number;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty() || line[0] == '#' || line.rfind("bot\t", 0) == 0)
            continue;
        std::vector<std::string> const cols = Split(line, '\t');
        if (cols.size() < 10 || cols.size() > 14)
        {
            error = "line " + std::to_string(number) + ": " + std::to_string(cols.size()) + " columns, not 10 to 14";
            return false;
        }
        Place const at{static_cast<std::uint32_t>(std::stoul(cols[4])), std::stof(cols[5]), std::stof(cols[6]),
                       std::stof(cols[7])};
        Snapshot bot =
            BotAt(std::stoull(cols[0]), static_cast<std::uint8_t>(std::stoul(cols[1])),
                  static_cast<std::uint8_t>(std::stoul(cols[2])), static_cast<std::uint8_t>(std::stoul(cols[3])), at);
        if (cols[8] != "-")
            for (std::string const& entry : Split(cols[8], ','))
            {
                std::vector<std::string> const f = Split(entry, ':');
                if (f.size() != 2 + QUEST_COUNTERS)
                {
                    error = "line " + std::to_string(number) + ": quest '" + entry + "' is not id:status:c1:c2:c3:c4";
                    return false;
                }
                QuestSlot slot;
                slot.quest = static_cast<std::uint32_t>(std::stoul(f[0]));
                std::uint32_t const status = static_cast<std::uint32_t>(std::stoul(f[1]));
                slot.state = status == QUEST_STATUS_COMPLETE ? QuestPlan::SLOT_COMPLETE
                             : status == QUEST_STATUS_FAILED ? SLOT_FAIL
                                                             : 0;
                for (std::size_t c = 0; c < QUEST_COUNTERS; ++c)
                    slot.counters[c] = static_cast<std::uint16_t>(std::stoul(f[2 + c]));
                bot.quests.push_back(slot);
            }
        if (cols[9] != "-")
            for (std::string const& id : Split(cols[9], ','))
                bot.rewardedQuests.push_back(static_cast<std::uint32_t>(std::stoul(id)));
        std::sort(bot.rewardedQuests.begin(), bot.rewardedQuests.end());
        if (cols.size() > 10 && cols[10] != "-")
            bot.money = static_cast<std::uint32_t>(std::stoul(cols[10]));
        if (cols.size() > 11 && cols[11] != "-")
            for (std::string const& entry : Split(cols[11], ','))
            {
                std::vector<std::string> const f = Split(entry, ':');
                if (f.size() != 2)
                {
                    error = "line " + std::to_string(number) + ": upgrade '" + entry + "' is not quest:tenths";
                    return false;
                }
                bot.upgrades.emplace_back(static_cast<std::uint32_t>(std::stoul(f[0])),
                                          static_cast<std::uint32_t>(std::stoul(f[1])));
            }
        std::sort(bot.upgrades.begin(), bot.upgrades.end());
        bot.strength.level = bot.level;
        if (cols.size() > 13 && cols[13] != "-")
            bot.strength.gearLag = std::stof(cols[13]);
        UnderWay underWay;
        if (cols.size() > 12 && cols[12] != "-")
        {
            std::vector<std::string> const f = Split(cols[12], ':');
            bool const word = f.size() == 2 && (f[0] == "field" || f[0] == "hand_in");
            underWay.node = word ? static_cast<std::uint32_t>(std::strtoul(f[1].c_str(), nullptr, 10)) : 0;
            if (!underWay.node)
            {
                error = "line " + std::to_string(number) + ": under_way '" + cols[12] +
                        "' is not field:node or hand_in:node";
                return false;
            }
            underWay.word = f[0] == "field" ? QuestOrderWord::Field : QuestOrderWord::HandIn;
        }
        std::size_t const held = bot.quests.size();
        states.push_back({std::move(bot), SizeOf(held), underWay});
    }
    if (states.empty())
        error = "no states in " + path.string();
    return !states.empty();
}

// --- One build

// `handIns`: with the far routes' hand-ins and moves; a group's plan prices no hand-ins
std::string Canon(Goals::RoutePlan const& plan, bool handIns = true)
{
    std::ostringstream out;
    out << std::hexfloat;
    for (QuestOrder const& order : plan.orders)
    {
        out << static_cast<int>(order.word) << ' ' << static_cast<int>(order.end) << ' ' << order.mapId << ' '
            << order.node << ' ' << order.x << ' ' << order.y << ' ' << order.z << ' ' << order.cell << ' '
            << order.allowanceYards << ' ' << order.walkMinutes << ' ' << order.minutes << ' ' << order.pricedMinutes
            << ' ' << order.worthPerMinute;
        for (QuestOrderNeed const& need : order.expected)
            out << " (" << need.quest << ' ' << need.objective << ' ' << need.credits << ')';
        out << '\n';
    }
    out << plan.worth << ' ' << plan.minutes << ' ' << plan.walkCalls << ' ' << plan.noWay << ' ' << plan.deadlyFields;
    for (QuestOrderNeed const& need : plan.unreached)
        out << " u(" << need.quest << ' ' << need.objective << ' ' << need.credits << ')';
    // A far route's hand-ins and its move
    if (handIns && !plan.handInStops.empty())
    {
        Goals::RoutePlan stops;
        stops.orders = plan.handInStops;
        out << "\nhand-in stops " << Canon(stops);
    }
    for (std::size_t i = 0; handIns && i < plan.handIns.size(); ++i)
    {
        FarHandIn const& one = plan.handIns[i];
        out << " h(" << one.quest << ' ' << one.node << ' ' << one.worth << ' ' << one.minutes << ' ' << one.taken
            << ' ' << one.unpriced << ')';
    }
    if (handIns)
        out << " m " << plan.move.zone << ' ' << plan.move.tripMinutes << ' ' << plan.move.content << ' '
            << plan.move.perMinute;
    for (Goals::RoutePlan const& far : plan.farRoutes)
        out << "\nfar " << far.cutShort << '\n' << Canon(far, handIns);
    return out.str();
}

// questing-3 QT2b: the near route alone, as the bench without --far builds it: the far routes and the far takes no
// node holds (unreached) are the far lane's
std::string NearCanon(Goals::RoutePlan plan)
{
    plan.farRoutes.clear();
    plan.unreached.clear();
    return Canon(plan);
}

// The route's first stop: none, or its node
std::pair<bool, std::uint32_t> FirstOf(Goals::RoutePlan const& plan)
{
    return plan.orders.empty() ? std::make_pair(false, 0u) : std::make_pair(true, plan.orders.front().node);
}

float RouteRate(Goals::RoutePlan const& plan) { return plan.minutes > 0.0f ? plan.worth / plan.minutes : 0.0f; }

float FirstRate(Goals::RoutePlan const& plan)
{
    return plan.orders.empty() ? 0.0f : plan.orders.front().worthPerMinute;
}

// questing-4 QU48: what a route has earned after the minutes, as NodeRoute::WorthAt: a walk earns nothing, a stay
// evenly over its priced time (an order's worth is its worth per minute of the priced stay times that stay)
float EarnedAt(Goals::RoutePlan const& plan, float minutes)
{
    float worth = 0.0f;
    float at = 0.0f;
    for (QuestOrder const& order : plan.orders)
    {
        at += order.walkMinutes;
        if (!(at < minutes))
            break;
        float const stay = order.pricedMinutes;
        float const whole = order.worthPerMinute * stay;
        if (stay > 0.0f && at + stay > minutes)
        {
            worth += whole * (minutes - at) / stay;
            break;
        }
        worth += whole;
        at += stay;
    }
    return worth;
}

// questing-3 QT27a: a state's route as a --per-state line's columns after the state's own: stops, worth, minutes,
// route and first stop worth per minute, the first stop's node, then each order as word:node:walk:priced:per-minute
// and its needs (quest/objective/credits, h a hand-in, t a take) joined by '+', orders joined by ';'
std::string PlanColumns(Goals::RoutePlan const& plan)
{
    auto const objective = [](std::uint32_t id)
    {
        return id == ORDER_HAND_IN ? std::string("h") : id == ORDER_TAKE ? std::string("t") : std::to_string(id);
    };
    char number[160];
    std::snprintf(number, sizeof(number), "%zu\t%.2f\t%.2f\t%.3f\t%.3f\t%u\t", plan.orders.size(), plan.worth,
                  plan.minutes, RouteRate(plan), FirstRate(plan), FirstOf(plan).second);
    std::string out = number;
    for (std::size_t i = 0; i < plan.orders.size(); ++i)
    {
        QuestOrder const& order = plan.orders[i];
        std::snprintf(number, sizeof(number), "%s%s:%u:%.2f:%.2f:%.3f:", i ? ";" : "", QuestOrderWordName(order.word),
                      order.node, order.walkMinutes, order.pricedMinutes, order.worthPerMinute);
        out += number;
        for (std::size_t n = 0; n < order.expected.size(); ++n)
            out += (n ? "+" : "") + std::to_string(order.expected[n].quest) + "/" +
                   objective(order.expected[n].objective) + "/" + std::to_string(order.expected[n].credits);
    }
    return plan.orders.empty() ? out + "-" : out;
}

// questing-3 QT2b: a far candidate's map and zone (the zone of the quest with the most of its worth; 0 for a quest
// sort or no quest known) and the zone's rank among the far zones by their nearest candidate's trip (1 the nearest;
// 0 without a zone)
struct FarZone
{
    std::uint32_t mapId{0};
    std::int32_t zone{0};
    std::size_t rank{0};
};

std::vector<FarZone> FarZones(TravelGraph const& graph, QuestIndex const& index,
                              std::vector<NodeRoute::ListedChoice> const& seen)
{
    std::vector<FarZone> zones(seen.size());
    std::map<std::pair<std::uint32_t, std::int32_t>, float> nearest;
    for (std::size_t i = 0; i < seen.size(); ++i)
    {
        NodeRoute::ListedChoice const& choice = seen[i];
        std::uint32_t const at = graph.IndexOfId(choice.node);
        zones[i].mapId = at == TravelGraph::NO_NODE ? 0 : graph.GetNode(at).mapId;
        auto const top = std::max_element(choice.quests.begin(), choice.quests.end(),
                                          [](NodeRoute::QuestPart const& a, NodeRoute::QuestPart const& b)
                                          { return a.worth < b.worth; });
        if (top != choice.quests.end())
            if (QuestRecord const* record = index.Find(top->quest))
                zones[i].zone = std::max(record->zoneOrSort, 0);
        if (!zones[i].zone)
            continue;
        auto const key = std::make_pair(zones[i].mapId, zones[i].zone);
        auto const known = nearest.find(key);
        if (known == nearest.end() || choice.walkMinutes < known->second)
            nearest[key] = choice.walkMinutes;
    }
    std::vector<std::pair<float, std::pair<std::uint32_t, std::int32_t>>> order;
    for (auto const& [key, trip] : nearest)
        order.push_back({trip, key});
    std::sort(order.begin(), order.end());
    std::map<std::pair<std::uint32_t, std::int32_t>, std::size_t> rankOf;
    for (std::size_t r = 0; r < order.size(); ++r)
        rankOf[order[r].second] = r + 1;
    for (FarZone& zone : zones)
        if (zone.zone)
            zone.rank = rankOf[{zone.mapId, zone.zone}];
    return zones;
}

// The median and the 90th percentile of a list (0 for none)
std::pair<float, float> MedianP90(std::vector<float> values)
{
    if (values.empty())
        return {0.0f, 0.0f};
    std::sort(values.begin(), values.end());
    return {values[values.size() / 2], values[std::min(values.size() - 1, values.size() * 9 / 10)]};
}

struct Totals
{
    std::size_t states{0};
    std::size_t heldMin{SIZE_MAX};
    std::size_t heldMax{0};
    double heldSum{0.0};
    std::vector<double> routeMicros;  // one per build
    std::array<double, PART_COUNT> partNanos{};
    double outerNanos{0.0};
    double logSlots{0}, needs{0}, takes{0}, listed{0}, priced{0}, offers{0}, candidates{0}, searches{0}, remembered{0},
        stops{0}, fieldStops{0}, deadlyAsks{0}, deadlyNodes{0}, awareness{0}, unreached{0}, noWay{0};
    std::array<std::size_t, STOP_COUNTS> stopCounts{};
    std::array<double, static_cast<std::size_t>(NodeRoute::TieWord::COUNT)> tied{};  // Meter::tied
};

struct Timed
{
    Goals::RoutePlan plan;
    double outerNanos{0.0};
    std::uint32_t asks{0};
};

// The first stop works the quest's credits and its hand-in follows before any other field stop
bool FinishesFirst(Goals::RoutePlan const& plan, std::uint32_t quest)
{
    auto const has = [quest](QuestOrder const& order, bool handIn)
    {
        return std::any_of(order.expected.begin(), order.expected.end(),
                           [quest, handIn](QuestOrderNeed const& need)
                           {
                               return need.quest == quest &&
                                      (handIn ? need.objective == ORDER_HAND_IN : need.objective < ORDER_TAKE);
                           });
    };
    if (plan.orders.empty() || !has(plan.orders.front(), false))
        return false;
    for (std::size_t i = 1; i < plan.orders.size(); ++i)
    {
        if (has(plan.orders[i], true))
            return true;
        if (plan.orders[i].word == QuestOrderWord::Field)
            return false;
    }
    return false;
}

constexpr unsigned long MAX_FIRSTS = 20;  // planner-3 PV8, --firsts: the whole routes compared at most

// questing-3 QT33: one arm of a rough figure. The price's own figures go through GoalRoute::Depth::rough (no bot sets
// it); the respawns scale the fixture's spawns before the world is built; the walks scale every reached node's
// seconds of each step's search (the at-hand reach, read from them as yards, too) and its bound

struct Switches
{
    GoalRoute::Depth depth{};
    float walk{1.0f};
    float respawn{1.0f};
    bool wideAll{false};     // logic cost LG18: the old arm, a wide search that settles every node it reaches
    bool handMutant{false};  // logic cost LH22: a mutant, the far hand-ins' searches not asked for the far place
    std::vector<std::string> names{};

    bool Add(std::string const& name)
    {
        QuestFields::RoughFigures& rough = depth.rough;
        if (name == "kill-0.5" || name == "kill-2")
            rough.killSeconds = name == "kill-2" ? 2.0f : 0.5f;
        else if (name == "object-0.5" || name == "object-2")
            rough.objectSeconds = name == "object-2" ? 2.0f : 0.5f;
        else if (name == "respawn-0.5" || name == "respawn-2")
            respawn = name == "respawn-2" ? 2.0f : 0.5f;
        else if (name == "walk-0.75" || name == "walk-1.33")
            walk = name == "walk-1.33" ? 1.33f : 0.75f;
        else if (name == "item-0.5" || name == "item-out")
            rough.itemCeiling = name == "item-out" ? 0.0f : 0.5f * Take::ITEM_CEILING_QUESTS;
        else if (name == "wide-all")
            wideAll = true;
        else if (name == "mutant-hand-ins")
            handMutant = true;
        else
            return false;
        names.push_back(name);
        return true;
    }

    // Planner-3 PV8: the first stops whose whole routes are compared (NodeRoute::Ask::firstStops; the bot's
    // FIRST_STOPS)
    bool Firsts(std::string const& value)
    {
        unsigned long const firsts = std::strtoul(value.c_str(), nullptr, 10);
        if (firsts < 1 || firsts > MAX_FIRSTS)
            return false;
        depth.firstStops = firsts;
        names.push_back("firsts-" + value);
        return true;
    }

    // The tie at the margin (a share of the best, at least 0 and below 1)
    bool Tie(std::string const& value)
    {
        float const margin = std::strtof(value.c_str(), nullptr);
        if (!(margin >= 0.0f && margin < 1.0f))
            return false;
        depth.tieMargin = margin;
        names.push_back("tie-" + value);
        return true;
    }

    // questing-3 QT1: each step's search bound in minutes (NodeRoute::Ask::boundMinutes; the bot's is BOUND_MINUTES),
    // to read what a wider search costs and which stops it adds on the bot's map
    bool Bound(std::string const& value)
    {
        float const minutes = std::strtof(value.c_str(), nullptr);
        if (!(minutes > 0.0f))
            return false;
        depth.boundMinutes = minutes;
        names.push_back("bound-" + value);
        return true;
    }

    // questing-3 QT2b: the far places asked (GoalRoute::Depth::farPlaces); no switch, the near route stays today's
    bool Far(std::string const& value)
    {
        long const places = std::strtol(value.c_str(), nullptr, 10);
        if (places < 1 || places > 9)
            return false;
        depth.farPlaces = static_cast<std::size_t>(places);
        return true;
    }

    // Logic cost LH21: the planner job's depth (GoalRoute::Builder); its zones once they are built (LiveZones)
    bool live{false};

    bool Live(std::string const& value)
    {
        live = value == "live";
        if (live)
            depth.farPlaces = GoalRoute::LIVE_FAR_PLACES;
        return live;
    }

    void LiveZones(NodeZones const& zones)
    {
        depth.drawZones = &zones;
        depth.areas = &zones;
        depth.zones = &zones;
        depth.taste = &FarTaste::FIRST_NUMBERS;
    }

    // The fixture's spawns with a respawn time, scaled (at least a second); returns how many changed
    std::size_t Respawns(BenchFixture::Fixture& fixture) const
    {
        std::size_t changed = 0;
        if (respawn == 1.0f)
            return changed;
        for (FieldSpawn& spawn : fixture.fieldSpawns)
        {
            if (!spawn.respawnSecs)
                continue;
            std::uint32_t const scaled = std::max<std::uint32_t>(
                1, static_cast<std::uint32_t>(std::lround(static_cast<double>(spawn.respawnSecs) * respawn)));
            changed += scaled != spawn.respawnSecs ? 1 : 0;
            spawn.respawnSecs = scaled;
        }
        return changed;
    }
};

// Planner-3 PV8: the hand-in out-and-back's yards and counts (Bench::Pv8)
constexpr float PV8_FAR_YARDS = 300.0f;
constexpr float PV8_NEAR_YARDS = 150.0f;

struct Pv8Counts
{
    std::size_t states{0};
    std::size_t capturedWrong{0};
    std::size_t compared{0};
    std::size_t handInFar{0};
    std::size_t near150{0};
    std::size_t near150Kept{0};
    std::size_t near150KeptBack{0};
    std::size_t near300{0};
    std::size_t near300Kept{0};
    std::size_t near300KeptBack{0};
    std::size_t outsideChanged{0};
    std::size_t outsideChangedBack{0};
};

// questing-3 QT33: the compared routes as the --per-state columns at_hand and compared
std::string ComparedColumns(NodeRoute::ComparedRoutes const& compared)
{
    std::string out = compared.atHand ? "1\t" : "0\t";
    if (compared.routes.empty())
        return out + "-";
    char number[48];
    for (std::size_t i = 0; i < compared.routes.size(); ++i)
    {
        std::snprintf(number, sizeof(number), "%s%.4f%s", i ? "," : "", compared.routes[i].worthAtCommon,
                      compared.routes[i].taken ? "*" : "");
        out += number;
    }
    return out;
}

struct Bench
{
    TravelGraph const& graph;
    World const& world;
    int repeats{1};
    std::array<Totals, SIZE_COUNT> totals{};
    std::size_t plansChecked{0};
    std::size_t plansDiffer{0};
    std::size_t timersChecked{0};
    std::size_t timersWrong{0};
    std::size_t routesWithStops{0};
    std::size_t routesWithFieldStops{0};
    std::vector<std::string> perState{};  // questing-3 QT27a: the --per-state lines
    Pv8Counts pv8{};
    std::size_t round4Level4{0};
    std::size_t round4Goldshire{0};
    std::size_t round4Kobolds{0};
    std::size_t round4Finished{0};
    Switches switches{};
    std::vector<std::string> underWayLines{};  // questing-3 QT36b: one per state with a stop under way
    std::array<std::size_t, UNDER_WAY_VERDICTS> underWayCounts{};
    std::size_t underWayMarginZeroDiffer{0};  // the key at margin 0 changed the route
    std::size_t underWayNoOfferDiffer{0};     // a stop under way that is no candidate changed the route
    // questing-3 QT2b: the far lane's figures (--far N), per far place in its order
    struct FarPlace
    {
        std::vector<float> trips;
        std::vector<float> rates;                    // its route's worth per minute
        std::vector<float> farther;                  // its trip over the nearest far candidate's
        std::array<std::size_t, FAR_RANKS> ranks{};  // its zone: the nearest far zone, 2nd or 3rd, later, none
        std::size_t otherMap{0};
        std::size_t northrend{0};
        std::size_t best{0};  // its route the best far route by worth per minute
    };
    std::vector<FarPlace> farPlaces{};
    std::vector<std::size_t> farCounts{};  // states by the far places they got
    std::vector<float> farNearest{};       // per state with a far candidate: the nearest one's trip
    std::vector<float> farZonesSeen{};     // per state with a far candidate: the far zones among the candidates
    std::size_t farNearChecked{0};
    std::size_t farNearDiffer{0};  // the near route with the far lane is not the one without
    // Logic cost LG18: with the far lane, the plan with the wide search ended at its listed nodes against the whole
    // search's (the old arm), the nodes each settled and the look's reads of nodes left unsettled
    std::size_t wideChecked{0};
    std::size_t wideDiffer{0};
    std::uint64_t wideExpandedCut{0};
    std::uint64_t wideExpandedWhole{0};
    std::uint64_t wideUnsearched{0};
    std::size_t farPlaceNear{0};  // a far place within the bound on the bot's map
    // Logic cost LH22: the arms of CompareRepairs
    static constexpr std::size_t OLD_HAND = 1;   // the far hand-ins' searches to their bound
    static constexpr std::size_t OLD_AHEAD = 2;  // the look ahead over every field
    static constexpr std::size_t OLD_BOTH = 3;
    static constexpr std::size_t REPAIR_ARMS = 4;
    struct RepairArm
    {
        double nanos{0.0};
        std::uint64_t expanded{0};
        std::size_t differ{0};
    };
    std::array<RepairArm, REPAIR_ARMS> repairArms{};
    std::size_t repairStates{0};
    // questing-4 QU48 (QU.36): the draw's arms (--draw; none first), the guids per state (--bots) and each node's zone
    std::vector<float> drawMargins{};
    std::vector<std::string> drawNames{};
    std::size_t drawBots{DRAW_BOTS};
    NodeZones const* zones{nullptr};
    struct DrawArm
    {
        std::size_t split{0};           // states whose guids take more than one first stop
        double distinct{0.0};           // the different first stops, summed over the states
        double topShare{0.0};           // the most taken first stop's share, summed over the states
        std::size_t changed{0};         // routes not the same guid's route without the draw
        std::size_t controlChanged{0};  // of them a control guid's (NodeRoute::InDrawControl)
        double earned{0.0};             // the routes' worth at the common time, summed
        double plainEarned{0.0};        // the routes without the draw at the same minutes, summed
        double changedEarned{0.0};      // the same of the changed routes alone
        double changedPlainEarned{0.0};
        std::vector<float> micros{};
    };
    std::vector<DrawArm> drawArms{};
    std::vector<std::string> drawLines{};
    std::size_t drawStates{0};
    std::size_t drawZoneless{0};  // states whose nearest node has no zone
    std::size_t drawWorthOff{0};  // routes whose EarnedAt at their own minutes is not their worth
    // A build with each step's search a NodeSearch over the bot's route snapshot (a job's) and awareness stubbed,
    // timed from outside
    // Logic cost LG18: `wideAll`, the old arm (Switches::wideAll): the wanted nodes left out of every search.
    // LH22: `handAll`, its old arm: left out of the bounded searches, which are the far hand-ins'
    Timed Run(Snapshot const& bot, GoalRoute::PartTimer const& timer, Meter* meter,
              GoalRoute::Depth const* depth = nullptr, bool wideAll = false, bool handAll = false) const
    {
        NodeRoute::Search search = NodeSearch(graph, bot.route, RouteCostInputs{});
        if (handAll || switches.handMutant)
            search = [inner = std::move(search), handAll](Place const& from, float boundSeconds,
                                                          std::span<std::uint32_t const> wanted)
            {
                if (boundSeconds < TravelRoute::UNREACHED && !wanted.empty())
                    wanted = handAll ? std::span<std::uint32_t const>() : wanted.subspan(1);
                return inner(from, boundSeconds, wanted);
            };
        if (switches.wideAll || wideAll)
            search = [inner = std::move(search)](Place const& from, float boundSeconds, std::span<std::uint32_t const>)
            { return inner(from, boundSeconds, {}); };
        if (switches.walk != 1.0f)
            search = [inner = std::move(search), walk = switches.walk](Place const& from, float boundSeconds,
                                                                       std::span<std::uint32_t const> wanted)
            {
                bool const bounded = boundSeconds < TravelRoute::UNREACHED;
                TravelRoute::NodeCosts costs = inner(from, bounded ? boundSeconds / walk : boundSeconds, wanted);
                costs.boundSeconds = boundSeconds;
                for (float& seconds : costs.seconds)
                    if (seconds < TravelRoute::UNREACHED)
                        seconds *= walk;
                return costs;
            };
        Goals::Situation situation;
        Goals::Model const model = Goals::Prepare(bot, situation);
        std::uint32_t awarenessAsks = 0;
        RouteContext context;
        context.quests = &world.index;
        context.weights = Goals::RouteWeightsFor(model);
        context.deadly = [&awarenessAsks](Place const&, std::uint8_t, std::uint8_t)
        {
            ++awarenessAsks;
            return false;
        };
        Timed timed;
        auto const started = std::chrono::steady_clock::now();
        timed.plan = GoalRoute::Build(graph, world.nodes, search, bot, context, situation, timer, meter,
                                      depth ? *depth : switches.depth);
        auto const ended = std::chrono::steady_clock::now();
        timed.outerNanos =
            static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(ended - started).count());
        timed.asks = awarenessAsks;
        return timed;
    }

    void Round4(Snapshot const& bot, Goals::RoutePlan const& plan)
    {
        if (bot.bot < ROUND4_FIRST || bot.bot > ROUND4_LEVEL4_LAST)
            return;
        ++round4Level4;
        if (!plan.orders.empty())
        {
            float const dx = plan.orders.front().x - GOLDSHIRE_X;
            float const dy = plan.orders.front().y - GOLDSHIRE_Y;
            round4Goldshire += dx * dx + dy * dy <= GOLDSHIRE_YARDS * GOLDSHIRE_YARDS ? 1 : 0;
        }
        if (bot.bot > ROUND4_KOBOLDS_LAST)
            return;
        ++round4Kobolds;
        round4Finished += FinishesFirst(plan, ROUND4_QUEST) ? 1 : 0;
    }

    void PrintRound4() const
    {
        if (round4Level4)
            std::printf(
                "round 4: Goldshire first in %zu of %zu level 4 states; quest %u at 6 of 8 finished and handed in "
                "first in %zu of %zu\n",
                round4Goldshire, round4Level4, ROUND4_QUEST, round4Finished, round4Kobolds);
    }

    // Planner-3 PV8: the hand-in out-and-back. The class: the first stop hands in a quest farther than PV8_FAR_YARDS
    // while the step's nearest field choice lies within PV8_NEAR_YARDS (the exit's) or PV8_FAR_YARDS (the case's);
    // both yards a graph walk at the bench's run speed. The candidate (PV9's): the compared route earning most per
    // minute over its whole length, once as is and once with the walk to the near work added to a route with no stop
    // at its node. Per class: the states whose taken route the candidate keeps; outside: those it changes
    std::string Pv8(Goals::RoutePlan const& plan, NodeRoute::ComparedRoutes const& compared)
    {
        ++pv8.states;
        pv8.capturedWrong += CapturedMatches(plan, compared) ? 0 : 1;
        float const yardsPerMinute = QuestPlan::DEFAULT_RUN_SPEED * QuestFields::SECONDS_PER_MINUTE;
        std::size_t taken = compared.routes.size();
        std::size_t best = compared.routes.size();
        std::size_t bestBack = compared.routes.size();
        float bestRate = 0.0f;
        float bestBackRate = 0.0f;
        std::string routes;
        char text[96];
        for (std::size_t i = 0; i < compared.routes.size(); ++i)
        {
            NodeRoute::ComparedRoute const& route = compared.routes[i];
            float const rate = route.minutes > 0.0f ? route.worth / route.minutes : 0.0f;
            bool const leaves = compared.nearWork.node && std::find(route.nodes.begin(), route.nodes.end(),
                                                                    compared.nearWork.node) == route.nodes.end();
            float const backMinutes = route.minutes + (leaves ? compared.nearWork.minutes : 0.0f);
            float const backRate = backMinutes > 0.0f ? route.worth / backMinutes : 0.0f;
            taken = route.taken ? i : taken;
            if (best == compared.routes.size() || rate > bestRate)
            {
                best = i;
                bestRate = rate;
            }
            if (bestBack == compared.routes.size() || backRate > bestBackRate)
            {
                bestBack = i;
                bestBackRate = backRate;
            }
            std::snprintf(text, sizeof(text), "%s%s:%u>%u>%u:%.4f:%.4f:%.2f:%.4f:%.4f%s", i ? "," : "",
                          QuestOrderWordName(route.word), route.node, route.nodes.size() > 1 ? route.nodes[1] : 0,
                          route.nodes.size() > 2 ? route.nodes[2] : 0, route.worthAtCommon, route.worth, route.minutes,
                          rate, backRate, route.taken ? "*" : "");
            routes += text;
        }
        std::string nearColumn = "-";
        if (compared.nearWork.node)
        {
            std::snprintf(text, sizeof(text), "%u:%.0f", compared.nearWork.node,
                          compared.nearWork.minutes * yardsPerMinute);
            nearColumn = text;
        }
        bool const rated = compared.routes.size() > 1 && taken < compared.routes.size();
        pv8.compared += rated ? 1 : 0;
        QuestOrder const* const first = plan.orders.empty() ? nullptr : &plan.orders.front();
        bool const handIn = first && first->word == QuestOrderWord::HandIn &&
                            std::any_of(first->expected.begin(), first->expected.end(),
                                        [](QuestOrderNeed const& need) { return need.objective == ORDER_HAND_IN; });
        bool const farHandIn = handIn && first->walkMinutes * yardsPerMinute > PV8_FAR_YARDS;
        float const nearYards = compared.nearWork.node ? compared.nearWork.minutes * yardsPerMinute : 0.0f;
        bool const near150 = farHandIn && compared.nearWork.node && nearYards <= PV8_NEAR_YARDS;
        bool const near300 = farHandIn && compared.nearWork.node && nearYards < PV8_FAR_YARDS;
        pv8.handInFar += farHandIn ? 1 : 0;
        pv8.near150 += near150 ? 1 : 0;
        pv8.near300 += near300 ? 1 : 0;
        if (rated)
        {
            // A route that earns as much per minute as the best keeps its place: only a larger rate changes it
            NodeRoute::ComparedRoute const& kept = compared.routes[taken];
            float const keptMinutes =
                kept.minutes + (compared.nearWork.node && std::find(kept.nodes.begin(), kept.nodes.end(),
                                                                    compared.nearWork.node) == kept.nodes.end()
                                    ? compared.nearWork.minutes
                                    : 0.0f);
            bool const keeps = !(bestRate > (kept.minutes > 0.0f ? kept.worth / kept.minutes : 0.0f));
            bool const keepsBack = !(bestBackRate > (keptMinutes > 0.0f ? kept.worth / keptMinutes : 0.0f));
            pv8.near150Kept += near150 && keeps ? 1 : 0;
            pv8.near150KeptBack += near150 && keepsBack ? 1 : 0;
            pv8.near300Kept += near300 && keeps ? 1 : 0;
            pv8.near300KeptBack += near300 && keepsBack ? 1 : 0;
            bool const firstChanges = !keeps && compared.routes[best].node != kept.node;
            bool const firstChangesBack = !keepsBack && compared.routes[bestBack].node != kept.node;
            pv8.outsideChanged += !near300 && firstChanges ? 1 : 0;
            pv8.outsideChangedBack += !near300 && firstChangesBack ? 1 : 0;
        }
        char const* const kind = near150 ? "near150" : near300 ? "near300" : farHandIn ? "farHandIn" : "-";
        return (routes.empty() ? std::string("-") : routes) + "\t" + nearColumn + "\t" + kind;
    }

    // The plan's compared routes (Goals::RoutePlan::compared, the `compared` rows) are the meter's, when it compared
    static bool CapturedMatches(Goals::RoutePlan const& plan, NodeRoute::ComparedRoutes const& compared)
    {
        if (compared.routes.size() < 2)
            return plan.compared.empty();
        if (plan.compared.size() != compared.routes.size())
            return false;
        for (std::size_t i = 0; i < compared.routes.size(); ++i)
        {
            NodeRoute::ComparedRoute const& route = compared.routes[i];
            Goals::RouteCompared const& row = plan.compared[i];
            if (row.node != route.node || row.taken != route.taken || row.worthAtCommon != route.worthAtCommon ||
                row.minutes != route.minutes || row.next != (route.nodes.size() > 1 ? route.nodes[1] : 0))
                return false;
        }
        return true;
    }

    void PrintPv8() const
    {
        std::printf(
            "\npv8 (hand-in first farther than %.0f yd; near work = the step's nearest field choice, graph walk "
            "at %.0f yd/s)\n",
            PV8_FAR_YARDS, QuestPlan::DEFAULT_RUN_SPEED);
        std::printf("  states %zu, with compared routes %zu; hand-in first far %zu\n", pv8.states, pv8.compared,
                    pv8.handInFar);
        std::printf(
            "  near work within %.0f yd: %zu, the taken route best per minute in %zu (with the walk back: %zu)\n",
            PV8_NEAR_YARDS, pv8.near150, pv8.near150Kept, pv8.near150KeptBack);
        std::printf(
            "  near work nearer than %.0f yd: %zu, the taken route best per minute in %zu (with the walk back: "
            "%zu)\n",
            PV8_FAR_YARDS, pv8.near300, pv8.near300Kept, pv8.near300KeptBack);
        std::printf("  outside that class the candidate changes the first stop in %zu (with the walk back: %zu)\n",
                    pv8.outsideChanged, pv8.outsideChangedBack);
    }

    // Logic cost LH22: the build against the old way of each repair (RepairArm), the arms in turn and the first one
    // shifted each round: the whole plan, the time and the nodes settled
    void CompareRepairs(Snapshot const& bot, std::string const& plain)
    {
        GoalRoute::Depth every = switches.depth;
        every.aheadEveryField = true;
        ++repairStates;
        for (int r = 0; r < repeats * static_cast<int>(REPAIR_ARMS); ++r)
        {
            std::size_t const arm = static_cast<std::size_t>(r + r / static_cast<int>(REPAIR_ARMS)) % REPAIR_ARMS;
            bool const handAll = arm == OLD_HAND || arm == OLD_BOTH;
            bool const aheadAll = arm == OLD_AHEAD || arm == OLD_BOTH;
            Meter meter;
            Timed const timed = Run(bot, {}, &meter, aheadAll ? &every : nullptr, false, handAll);
            RepairArm& sum = repairArms[arm];
            sum.nanos += timed.outerNanos;
            sum.expanded += meter.expanded;
            sum.differ += Canon(timed.plan) == plain ? 0 : 1;
        }
    }

    void Measure(State const& state)
    {
        Snapshot bot = state.bot;
        TakeFixture::Answer(bot, world.index);
        if (switches.live && zones)
        {
            std::vector<std::uint32_t> const nearest =
                graph.NearestNodes(bot.position.map, bot.position.x, bot.position.y, bot.position.z, 1);
            bot.zone = nearest.empty() ? 0 : zones->ZoneOf(nearest.front());
        }
        Totals& t = totals[state.size];
        ++t.states;
        t.heldMin = std::min(t.heldMin, bot.quests.size());
        t.heldMax = std::max(t.heldMax, bot.quests.size());
        t.heldSum += static_cast<double>(bot.quests.size());

        // The warm-up, without a meter: the plan every metered build must equal
        Goals::RoutePlan const plainPlan = Run(bot, {}, nullptr).plan;
        std::string const plain = Canon(plainPlan);
        if (switches.depth.farPlaces)
        {
            Meter cutMeter;
            Meter wholeMeter;
            std::string const cut = Canon(Run(bot, {}, &cutMeter).plan);
            std::string const whole = Canon(Run(bot, {}, &wholeMeter, nullptr, true).plan);
            ++wideChecked;
            wideDiffer += cut == plain && whole == plain ? 0 : 1;
            wideExpandedCut += cutMeter.expanded;
            wideExpandedWhole += wholeMeter.expanded;
            wideUnsearched += cutMeter.unsearched + wholeMeter.unsearched;
            CompareRepairs(bot, plain);
        }
        double stateMicros = 0.0;
        double stateWorst = 0.0;
        std::vector<std::string> names;
        GoalRoute::PartTimer const named = [&names](char const* part, std::uint64_t) { names.emplace_back(part); };
        ++plansChecked;
        plansDiffer += Canon(Run(bot, named, nullptr).plan) == plain ? 0 : 1;
        std::vector<std::string> expected = {GoalRoute::PART_NEEDS, GoalRoute::PART_STOPS,  GoalRoute::PART_SEARCH,
                                             GoalRoute::PART_LIST,  GoalRoute::PART_OFFERS, GoalRoute::PART_CHOOSE};
        if (switches.depth.farPlaces)  // questing-3 QT3c: the far lane's part, timed only when far places are asked
            expected.emplace_back(GoalRoute::PART_FAR);
        // Logic cost LG5: the count rows follow
        for (char const* count :
             {GoalRoute::PART_SEARCHES, GoalRoute::PART_EXPANDED, GoalRoute::PART_LISTED, GoalRoute::PART_HANDIN})
            expected.emplace_back(count);
        ++timersChecked;
        timersWrong += names == expected ? 0 : 1;
        std::uint64_t needsMicros = 0;
        GoalRoute::PartTimer const needsTimer = [&needsMicros](char const* part, std::uint64_t micros)
        {
            if (std::strcmp(part, GoalRoute::PART_NEEDS) == 0)
                needsMicros = micros;
        };
        NodeRoute::ComparedRoutes compared;
        std::vector<NodeRoute::ListedChoice> farSeen;
        for (int r = 0; r < repeats; ++r)
        {
            Meter meter;
            meter.compared = r ? nullptr : &compared;
            meter.farSeen = r ? nullptr : &farSeen;
            needsMicros = 0;
            Timed const timed = Run(bot, needsTimer, &meter);
            Goals::RoutePlan const& plan = timed.plan;
            ++plansChecked;
            plansDiffer += Canon(plan) == plain ? 0 : 1;
            t.routeMicros.push_back(timed.outerNanos / 1000.0);
            stateMicros += timed.outerNanos / 1000.0;
            stateWorst = std::max(stateWorst, timed.outerNanos / 1000.0);
            t.outerNanos += timed.outerNanos;
            t.partNanos[0] += static_cast<double>(needsMicros) * 1000.0;
            for (std::size_t p = 0; p < Meter::PARTS; ++p)
                t.partNanos[1 + p] += static_cast<double>(meter.nanos[p]);
            t.logSlots += static_cast<double>(bot.quests.size());
            t.needs += meter.needs;
            t.takes += meter.takes;
            t.listed += meter.listed;
            t.priced += meter.priced;
            t.offers += meter.offers;
            t.candidates += meter.candidates;
            t.searches += meter.searches;
            t.remembered += meter.remembered;
            t.stops += static_cast<double>(plan.orders.size());
            t.fieldStops += meter.fieldStops;
            for (std::size_t k = 0; k < t.tied.size(); ++k)
                t.tied[k] += meter.tied[k];
            t.deadlyAsks += meter.deadlyAsks;
            t.deadlyNodes += meter.deadlyNodes;
            t.awareness += timed.asks;
            t.unreached += plan.unreached.size();
            t.noWay += plan.noWay ? 1 : 0;
            ++t.stopCounts[std::min(plan.orders.size(), STOP_COUNTS - 1)];
            routesWithStops += plan.orders.empty() ? 0 : 1;
            routesWithFieldStops += meter.fieldStops ? 1 : 0;
        }
        char head[160];
        std::snprintf(head, sizeof(head), "%llu\t%u\t%zu\t%u\t%.1f\t%.1f\t", static_cast<unsigned long long>(bot.bot),
                      static_cast<unsigned>(bot.level), bot.quests.size(), SIZES[state.size], stateMicros / repeats,
                      stateWorst);
        std::string const tie = NodeRoute::TIE_WORDS[std::min<std::size_t>(plainPlan.tie, UNDER_WAY_LAST_WORD)];
        // questing-3 QT2b: the near route with the far lane is the one without, stop by stop
        std::string farColumn = "-";
        if (switches.depth.farPlaces)
        {
            GoalRoute::Depth nearDepth = switches.depth;
            nearDepth.farPlaces = 0;
            ++farNearChecked;
            farNearDiffer += NearCanon(Run(bot, {}, nullptr, &nearDepth).plan) == NearCanon(plainPlan) ? 0 : 1;
            farColumn = Far(bot, plainPlan, farSeen);
        }
        perState.push_back(head + PlanColumns(plainPlan) + "\t" + ComparedColumns(compared) + "\t" + tie + "\t" +
                           (state.underWay.node ? UnderWayColumns(bot, state.underWay, plainPlan, plain)
                                                : std::string("-\t-\t-\t-\t-\t-")) +
                           "\t" + farColumn + "\t" + Pv8(plainPlan, compared));
        Round4(bot, plainPlan);
        Draws(bot, plainPlan);
    }

    // Questing-4 QU48 (QU.36): the state for drawBots guids, without a draw (the first arm, which must be the state's
    // route) and with the draw at each margin, in the zone of the state's nearest graph node
    void Draws(Snapshot bot, Goals::RoutePlan const& plain)
    {
        if (drawMargins.empty() || !zones)
            return;
        drawArms.resize(drawMargins.size() + 1);
        std::vector<std::uint32_t> const nearest =
            graph.NearestNodes(bot.position.map, bot.position.x, bot.position.y, bot.position.z, 1);
        bot.zone = nearest.empty() ? 0 : zones->ZoneOf(nearest.front());
        ++drawStates;
        drawZoneless += bot.zone ? 0 : 1;
        char text[96];
        std::snprintf(text, sizeof(text), "draw %llu level %u zone %u:", static_cast<unsigned long long>(bot.bot),
                      static_cast<unsigned>(bot.level), bot.zone);
        std::string line = text;
        std::string const plainCanon = Canon(plain);
        std::vector<Goals::RoutePlan> without(drawBots);
        for (std::size_t a = 0; a < drawArms.size(); ++a)
        {
            DrawArm& arm = drawArms[a];
            GoalRoute::Depth depth = switches.depth;
            if (a)
            {
                depth.drawZones = zones;
                depth.drawMargin = drawMargins[a - 1];
            }
            std::map<std::uint32_t, std::size_t> firsts;
            for (std::size_t k = 0; k < drawBots; ++k)
            {
                Snapshot one = bot;
                // guids spread over the control residue ((guid / 10) % 100, 13 apart): about a tenth fall in it
                one.bot = bot.bot * 1000 + (k * 13 % 100) * 10;
                Timed timed = Run(one, {}, nullptr, &depth);
                arm.micros.push_back(static_cast<float>(timed.outerNanos / 1000.0));
                ++firsts[FirstOf(timed.plan).second];
                Goals::RoutePlan const& base = a ? without[k] : plain;
                bool const same = Canon(timed.plan) == (a ? Canon(base) : plainCanon);
                float const common = std::min(base.minutes, timed.plan.minutes);
                float const earned = EarnedAt(timed.plan, common);
                float const baseEarned = EarnedAt(base, common);
                arm.changed += same ? 0 : 1;
                arm.controlChanged += !same && NodeRoute::InDrawControl(one.bot) ? 1 : 0;
                arm.earned += earned;
                arm.plainEarned += baseEarned;
                arm.changedEarned += same ? 0.0f : earned;
                arm.changedPlainEarned += same ? 0.0f : baseEarned;
                drawWorthOff += std::fabs(EarnedAt(timed.plan, timed.plan.minutes) - timed.plan.worth) >
                                        1e-3f * std::max(1.0f, timed.plan.worth)
                                    ? 1
                                    : 0;
                if (!a)
                    without[k] = std::move(timed.plan);
            }
            std::size_t most = 0;
            for (auto const& [node, count] : firsts)
                most = std::max(most, count);
            double const share = static_cast<double>(most) / static_cast<double>(drawBots);
            arm.split += firsts.size() > 1 ? 1 : 0;
            arm.distinct += static_cast<double>(firsts.size());
            arm.topShare += share;
            std::snprintf(text, sizeof(text), " %s %zu %.0f%%", a ? drawNames[a - 1].c_str() : "none", firsts.size(),
                          100.0 * share);
            line += text;
        }
        drawLines.push_back(line);
    }

    void PrintDraws() const
    {
        if (drawArms.empty())
            return;
        std::printf(
            "\ndraw (per state and arm: the different first stops among %zu guids, the most taken one's share)\n",
            drawBots);
        for (std::string const& line : drawLines)
            std::printf("%s\n", line.c_str());
        std::printf(
            "draw: %zu states (%zu without a zone), %zu guids each; routes whose earned worth at their own minutes is "
            "not their worth %zu\n",
            drawStates, drawZoneless, drawBots, drawWorthOff);
        for (std::size_t a = 0; a < drawArms.size(); ++a)
        {
            DrawArm const& arm = drawArms[a];
            double const states = static_cast<double>(std::max<std::size_t>(drawStates, 1));
            double micros = 0.0;
            float worst = 0.0f;
            for (float const one : arm.micros)
            {
                micros += one;
                worst = std::max(worst, one);
            }
            micros /= static_cast<double>(std::max<std::size_t>(arm.micros.size(), 1));
            std::printf(
                "draw %s: states split %zu of %zu, different first stops %.2f mean, the most taken one's share %.0f%% "
                "mean; routes changed %zu of %zu (control guids %zu); earned at the common time %.1f%% of the route "
                "without the draw (the changed routes %.1f%%); %.0f us per route mean, %.0f worst\n",
                a ? drawNames[a - 1].c_str() : "none", arm.split, drawStates, arm.distinct / states,
                100.0 * arm.topShare / states, arm.changed, arm.micros.size(), arm.controlChanged,
                arm.plainEarned > 0.0 ? 100.0 * arm.earned / arm.plainEarned : 100.0,
                arm.changedPlainEarned > 0.0 ? 100.0 * arm.changedEarned / arm.changedPlainEarned : 100.0, micros,
                static_cast<double>(worst));
        }
    }

    // questing-3 QT2b: a state's far places counted and as the --per-state column far
    std::string Far(Snapshot const& bot, Goals::RoutePlan const& plan, std::vector<NodeRoute::ListedChoice> const& seen)
    {
        std::size_t const asked = switches.depth.farPlaces;
        farPlaces.resize(std::max(farPlaces.size(), asked));
        farCounts.resize(std::max(farCounts.size(), asked + 1));
        ++farCounts[std::min(plan.farRoutes.size(), asked)];
        std::vector<FarZone> const zones = FarZones(graph, world.index, seen);
        float nearest = 0.0f;
        std::size_t ranked = 0;
        for (std::size_t i = 0; i < seen.size(); ++i)
        {
            nearest = i ? std::min(nearest, seen[i].walkMinutes) : seen[i].walkMinutes;
            ranked = std::max(ranked, zones[i].rank);
        }
        if (!seen.empty())
        {
            farNearest.push_back(nearest);
            farZonesSeen.push_back(static_cast<float>(ranked));
        }
        std::string out;
        float bestRate = -1.0f;
        std::size_t bestAt = 0;
        for (std::size_t k = 0; k < plan.farRoutes.size() && k < asked; ++k)
        {
            Goals::RoutePlan const& route = plan.farRoutes[k];
            if (route.orders.empty())
                continue;
            QuestOrder const& stop = route.orders.front();
            auto const at = std::find_if(seen.begin(), seen.end(), [&stop](NodeRoute::ListedChoice const& choice)
                                         { return choice.taken && choice.node == stop.node; });
            FarZone const zone =
                at != seen.end() ? zones[static_cast<std::size_t>(at - seen.begin())] : FarZone{stop.mapId, 0, 0};
            float const rate = RouteRate(route);
            FarPlace& place = farPlaces[k];
            place.trips.push_back(stop.walkMinutes);
            place.rates.push_back(rate);
            if (nearest > 0.0f)
                place.farther.push_back(stop.walkMinutes / nearest);
            ++place.ranks[zone.rank == 0 ? 3 : zone.rank == 1 ? 0 : zone.rank <= 3 ? 1 : 2];
            place.otherMap += stop.mapId != bot.position.map ? 1 : 0;
            place.northrend += stop.mapId == NORTHREND_MAP ? 1 : 0;
            farPlaceNear += stop.mapId == bot.position.map && stop.walkMinutes <= switches.depth.boundMinutes ? 1 : 0;
            if (rate > bestRate)
            {
                bestRate = rate;
                bestAt = k;
            }
            char number[200];
            std::snprintf(number, sizeof(number), "%s%u:%u:%d:%zu:%.2f:%zu:%.2f:%.2f:%.3f", out.empty() ? "" : ";",
                          stop.node, stop.mapId, zone.zone, zone.rank, stop.walkMinutes, route.orders.size(),
                          route.worth, route.minutes, rate);
            out += number;
        }
        if (!out.empty())
            ++farPlaces[bestAt].best;
        return out.empty() ? "-" : out;
    }

    void PrintFar() const
    {
        if (!switches.depth.farPlaces)
            return;
        std::printf("far places asked %zu; states by far places got:", switches.depth.farPlaces);
        for (std::size_t n = 0; n < farCounts.size(); ++n)
            std::printf(" %zu: %zu", n, farCounts[n]);
        auto const [nearMedian, nearP90] = MedianP90(farNearest);
        auto const [zonesMedian, zonesP90] = MedianP90(farZonesSeen);
        std::printf(
            "\nfar candidates: in %zu states; the nearest one's trip median %.1f p90 %.1f min; far zones among "
            "them median %.0f p90 %.0f\n",
            farNearest.size(), nearMedian, nearP90, zonesMedian, zonesP90);
        for (std::size_t k = 0; k < farPlaces.size(); ++k)
        {
            FarPlace const& place = farPlaces[k];
            auto const [tripMedian, tripP90] = MedianP90(place.trips);
            auto const [rateMedian, rateP90] = MedianP90(place.rates);
            auto const [fartherMedian, fartherP90] = MedianP90(place.farther);
            std::printf(
                "far place %zu: %zu states; trip median %.1f p90 %.1f min (x%.2f p90 x%.2f the nearest far "
                "candidate's); route worth per minute median %.3f p90 %.3f; zone the nearest far zone %zu, "
                "2nd-3rd %zu, later %zu, none %zu; on another map %zu (Northrend %zu); best far route %zu\n",
                k + 1, place.trips.size(), tripMedian, tripP90, fartherMedian, fartherP90, rateMedian, rateP90,
                place.ranks[0], place.ranks[1], place.ranks[2], place.ranks[3], place.otherMap, place.northrend,
                place.best);
        }
    }

    // questing-3 QT36b: the state built again with the stop under way as the tie's key (QT.25): the first stop and its
    // tie word, the stop under way's value as a share of the best choice's, and why the key did or did not keep it.
    // Two invariants are counted: at margin 0 the key changes nothing, nor does a stop under way that is no candidate
    std::string UnderWayColumns(Snapshot const& bot, UnderWay const& underWay, Goals::RoutePlan const& plainPlan,
                                std::string const& plain)
    {
        GoalRoute::Depth keyDepth = switches.depth;
        keyDepth.underWay = underWay;
        Meter keyMeter;
        NodeRoute::ComparedRoutes keyCompared;
        keyMeter.compared = &keyCompared;
        Goals::RoutePlan const keyed = Run(bot, {}, &keyMeter, &keyDepth).plan;

        // At margin 0 the tie moves nothing: the choices are listed by value, the best first, the stop under way among
        // them (ListChoices); and the key changes no route there
        GoalRoute::Depth zero = switches.depth;
        zero.tieMargin = 0.0f;
        std::string const zeroPlain = Canon(Run(bot, {}, nullptr, &zero).plan);
        zero.underWay = underWay;
        Meter zeroMeter;
        std::vector<NodeRoute::ListedChoice> listed;
        zeroMeter.choices = &listed;
        underWayMarginZeroDiffer += Canon(Run(bot, {}, &zeroMeter, &zero).plan) == zeroPlain ? 0 : 1;
        bool const handIn = underWay.word == QuestOrderWord::HandIn;
        auto const isUnderWay = [&underWay, handIn](NodeRoute::ListedChoice const& choice)
        { return choice.node == underWay.node && (choice.kind != NodeRoute::ChoiceKind::Field) == handIn; };
        auto const found = std::find_if(listed.begin(), listed.end(), isUnderWay);
        float const best = listed.empty() ? 0.0f : listed.front().value;
        float const share = found != listed.end() && best > 0.0f ? found->value / best : -1.0f;

        auto const startsWith = [&underWay](Goals::RoutePlan const& plan)
        {
            return !plan.orders.empty() && plan.orders.front().node == underWay.node &&
                   plan.orders.front().word == underWay.word;
        };
        UnderWayVerdict verdict = UnderWayVerdict::RouteBeyond;
        if (startsWith(plainPlan))
            verdict = UnderWayVerdict::Already;
        else if (startsWith(keyed))
            verdict = UnderWayVerdict::Kept;
        else if (keyCompared.atHand)
            verdict = UnderWayVerdict::AtHand;
        else if (found == listed.end())
            verdict = UnderWayVerdict::NoOffer;
        else if (share < 1.0f - keyDepth.tieMargin)
            verdict = UnderWayVerdict::BelowMargin;
        ++underWayCounts[static_cast<std::size_t>(verdict)];
        underWayNoOfferDiffer += verdict == UnderWayVerdict::NoOffer && Canon(keyed) != plain ? 1 : 0;

        auto const first = [](Goals::RoutePlan const& plan)
        {
            return plan.orders.empty() ? std::string("-")
                                       : std::string(QuestOrderWordName(plan.orders.front().word)) + ":" +
                                             std::to_string(plan.orders.front().node);
        };
        std::string const uw = std::string(QuestOrderWordName(underWay.word)) + ":" + std::to_string(underWay.node);
        char number[64];
        std::snprintf(number, sizeof(number), "%.3f", share);
        std::string const shareText = share < 0.0f ? "-" : number;
        std::string const keyTie = NodeRoute::TIE_WORDS[std::min<std::size_t>(keyed.tie, UNDER_WAY_LAST_WORD)];
        std::string const plainTie = NodeRoute::TIE_WORDS[std::min<std::size_t>(plainPlan.tie, UNDER_WAY_LAST_WORD)];
        char line[320];
        std::snprintf(line, sizeof(line),
                      "under way %llu: %s (%s of the best choice); without the key %s at %.3f/min, tie %s; with it %s "
                      "at %.3f/min, tie %s: %s\n",
                      static_cast<unsigned long long>(bot.bot), uw.c_str(), shareText.c_str(), first(plainPlan).c_str(),
                      FirstRate(plainPlan), plainTie.c_str(), first(keyed).c_str(), FirstRate(keyed), keyTie.c_str(),
                      UNDER_WAY_VERDICT_NAMES[static_cast<std::size_t>(verdict)]);
        underWayLines.emplace_back(line);
        std::snprintf(number, sizeof(number), "%.3f", FirstRate(keyed));
        return uw + "\t" + shareText + "\t" + first(keyed) + "\t" + number + "\t" + keyTie + "\t" +
               UNDER_WAY_VERDICT_NAMES[static_cast<std::size_t>(verdict)];
    }

    void PrintUnderWay() const
    {
        if (underWayLines.empty())
            return;
        for (std::string const& line : underWayLines)
            std::printf("%s", line.c_str());
        std::printf("under way: %zu states;", underWayLines.size());
        for (std::size_t v = 0; v < UNDER_WAY_VERDICTS; ++v)
            std::printf("%s %s %zu", v ? "," : "", UNDER_WAY_VERDICT_NAMES[v], underWayCounts[v]);
        std::printf("\n");
        Check(underWayMarginZeroDiffer == 0, "under way: at margin 0 the key changes no route (" +
                                                 std::to_string(underWayMarginZeroDiffer) + " of " +
                                                 std::to_string(underWayLines.size()) + " differ)");
        Check(underWayNoOfferDiffer == 0, "under way: a stop under way that is no candidate changes no route (" +
                                              std::to_string(underWayNoOfferDiffer) + " differ)");
    }

    void Print() const
    {
        static char const* const PART_NAMES[PART_COUNT] = {"needs", "search", "list", "offers", "choose"};
        for (std::size_t size = 0; size < SIZE_COUNT; ++size)
        {
            Totals const& t = totals[size];
            if (!t.states)
                continue;
            std::vector<double> sorted = t.routeMicros;
            std::sort(sorted.begin(), sorted.end());
            double const builds = static_cast<double>(sorted.size());
            double const mean = t.outerNanos / 1000.0 / builds;
            double partSum = 0.0;
            for (double const nanos : t.partNanos)
                partSum += nanos;
            std::printf("size ~%u: states=%zu builds=%zu quests held min %zu mean %.1f max %zu\n", SIZES[size],
                        t.states, sorted.size(), t.heldMin, t.heldSum / static_cast<double>(t.states), t.heldMax);
            std::printf("  us per route: mean %.1f median %.1f max %.1f\n", mean, sorted[sorted.size() / 2],
                        sorted.back());
            for (std::size_t p = 0; p < PART_COUNT; ++p)
                std::printf("  part %-7s %10.1f us per route  %5.1f %%\n", PART_NAMES[p],
                            t.partNanos[p] / 1000.0 / builds, 100.0 * t.partNanos[p] / t.outerNanos);
            std::printf("  part stops   %10.1f us per route (search + list + offers + choose)\n",
                        (partSum - t.partNanos[0]) / 1000.0 / builds);
            std::printf("  parts' sum / route time: %.3f\n", partSum / t.outerNanos);
            std::printf(
                "  per route: log %.1f, needs %.1f, takes asked %.1f, listed %.1f, priced %.1f, offers %.1f, "
                "candidates %.1f, searches %.2f (%.1f us a search) and %.2f steps that read one again, stops %.2f\n",
                t.logSlots / builds, t.needs / builds, t.takes / builds, t.listed / builds, t.priced / builds,
                t.offers / builds, t.candidates / builds, t.searches / builds,
                t.searches ? t.partNanos[1] / 1000.0 / t.searches : 0.0, t.remembered / builds, t.stops / builds);
            std::printf(
                "  per route: deadly asks %.1f, deadly nodes %.2f, awareness asks %.1f, unreached %.2f, no way %.2f; "
                "field stops %.2f\n",
                t.deadlyAsks / builds, t.deadlyNodes / builds, t.awareness / builds, t.unreached / builds,
                t.noWay / builds, t.fieldStops / builds);
            std::printf("  routes by stops:");
            for (std::size_t n = 0; n < STOP_COUNTS; ++n)
                std::printf(" %zu%s %zu", n, n + 1 == STOP_COUNTS ? "+:" : ":", t.stopCounts[n]);
            std::printf("\n  routes by what the tie decided of the first stop:");
            for (std::size_t k = 0; k < t.tied.size(); ++k)
                std::printf(" %s %.0f", NodeRoute::TIE_WORDS[k], t.tied[k]);
            std::printf("\n");
        }
    }

    void Checks() const
    {
        Check(pv8.capturedWrong == 0,
              "the plan's compared routes are the meter's: " + std::to_string(pv8.capturedWrong) + " of " +
                  std::to_string(pv8.states) + " differ");
        Check(plansChecked > 0 && plansDiffer == 0,
              "the plan is the same with and without a meter: " + std::to_string(plansDiffer) + " of " +
                  std::to_string(plansChecked) + " differ");
        Check(timersChecked > 0 && timersWrong == 0,
              "a timer gets each of the six parts (seven with --far) and the four counts once per build: " +
                  std::to_string(timersWrong) + " wrong");
        for (std::size_t size = 0; size < SIZE_COUNT; ++size)
        {
            Totals const& t = totals[size];
            if (!t.states)
                continue;
            double partSum = 0.0;
            for (double const nanos : t.partNanos)
                partSum += nanos;
            double const ratio = partSum / t.outerNanos;
            Check(std::fabs(ratio - 1.0) <= PARTS_SLACK, "size ~" + std::to_string(SIZES[size]) +
                                                             ": the parts sum to the route's time within a tenth (" +
                                                             std::to_string(ratio) + ")");
        }
        if (switches.depth.farPlaces)
        {
            std::printf(
                "far (logic cost LG18): wide search ended at its listed nodes against the whole one: %zu "
                "states, %zu differ, nodes settled %llu against %llu, unsettled nodes read %llu\n",
                wideChecked, wideDiffer, static_cast<unsigned long long>(wideExpandedCut),
                static_cast<unsigned long long>(wideExpandedWhole), static_cast<unsigned long long>(wideUnsearched));
            Check(wideChecked > 0 && wideDiffer == 0 && wideUnsearched == 0 && wideExpandedCut <= wideExpandedWhole,
                  "far (logic cost LG18): the wide search ended at its listed nodes gives the whole search's plan, "
                  "stop for stop, and reads no node it left unsettled (" +
                      std::to_string(wideDiffer) + " of " + std::to_string(wideChecked) + " differ)");
            static constexpr char const* REPAIRS[REPAIR_ARMS] = {"new", "old hand-in searches", "old look ahead",
                                                                 "old both"};
            double const builds = static_cast<double>(std::max<std::size_t>(1, repairStates * repeats));
            for (std::size_t arm = 0; arm < REPAIR_ARMS; ++arm)
                std::printf(
                    "far (logic cost LH22): %s: %.2f ms and %.0f nodes settled per build, %zu of %zu plans "
                    "differ\n",
                    REPAIRS[arm], repairArms[arm].nanos / builds / 1e6,
                    static_cast<double>(repairArms[arm].expanded) / builds, repairArms[arm].differ,
                    repairStates * repeats);
            Check(repairStates > 0 && !repairArms[0].differ && !repairArms[OLD_HAND].differ &&
                      !repairArms[OLD_AHEAD].differ && !repairArms[OLD_BOTH].differ,
                  "far (logic cost LH22): the old way of each repair gives the build's plan");
            Check(farNearChecked > 0 && farNearDiffer == 0,
                  "far: the near route with the far lane is the one without, stop by stop (" +
                      std::to_string(farNearDiffer) + " of " + std::to_string(farNearChecked) + " differ)");
            Check(farPlaceNear == 0,
                  "far: no far place lies within the bound on the bot's map (" + std::to_string(farPlaceNear) + " do)");
        }
        if (!drawArms.empty())
        {
            Check(drawArms[0].changed == 0,
                  "draw: the guid and the zone alone change no route (" + std::to_string(drawArms[0].changed) + " do)");
            std::size_t controlChanged = 0;
            for (DrawArm const& arm : drawArms)
                controlChanged += arm.controlChanged;
            Check(controlChanged == 0, "draw: a control guid's route is the one without the draw (" +
                                           std::to_string(controlChanged) + " differ)");
        }
        Check(routesWithStops > 0, "some route has a stop");
        Check(routesWithFieldStops > 0, "some route has a field stop");
        if (round4Level4 && switches.names.empty())
        {
            std::string const rule = "round 4: ";
            Check(round4Goldshire == 0, rule + "no level 4 state goes to Goldshire first (" +
                                            std::to_string(round4Goldshire) + " of " + std::to_string(round4Level4) +
                                            " do)");
            Check(round4Kobolds > 0 && round4Finished == round4Kobolds,
                  rule + "quest 15 at 6 of 8 is finished and handed in first (" + std::to_string(round4Finished) +
                      " of " + std::to_string(round4Kobolds) + ")");
        }
    }
};

bool ReadFile(std::filesystem::path const& path, std::string& bytes)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return false;
    bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return true;
}
// --- Groups (groups-guilds WS2a): quest groups from the recorded states

constexpr std::size_t GROUP_LEVEL_GAP = 4;       // WS.3, WS.28: about the yellow band
constexpr std::uint64_t TWIN_GUID = 1ull << 40;  // added to a state's guid for its twin
constexpr float TWIN_TOLERANCE = 0.001f;         // a twin below its own rate by more is below
constexpr std::size_t TWIN_ROWS = 6;             // the twins below alone printed with their routes
constexpr std::size_t FAR_LONE_ROWS = 12;        // groups-2 GR2: the lone states with a far move printed
constexpr std::size_t TABLE_PAIRS = 60;          // WS18c: pairs built per overlap class, spread over those found
constexpr std::size_t TABLE_GROUPS = 150;        // WS18c: cycling groups of the size table

// groups-guilds WS18c: what two bots' open objectives of the quests both hold have in common
enum class Overlap : std::uint8_t
{
    None,
    Kills,
    Items,
    Both,
    Count
};
constexpr std::size_t OVERLAPS = static_cast<std::size_t>(Overlap::Count);
constexpr std::array<char const*, OVERLAPS> OVERLAP_NAMES = {"none", "kills", "items", "both"};

// One row of the join and stay tables: the groups built, their members' figures, and the one rule's verdicts on them
// at a tuning, each member asked once as the newcomer to the others (WS18c: read at several tunings for the sweep)
struct Tally
{
    std::vector<std::vector<QuestGroupRules::Member>> built;
    std::vector<float> ratios;  // shared over alone per member with a rate alone

    struct Verdicts
    {
        std::size_t groups{0};
        std::size_t members{0};
        std::size_t joins{0};
        std::size_t formed{0};  // groups with at least one such join
        std::size_t stays{0};
        std::size_t whole{0};  // groups in which every member stays
    };

    static double Percent(std::size_t part, std::size_t of)
    {
        return of ? 100.0 * static_cast<double>(part) / static_cast<double>(of) : 0.0;
    }

    Verdicts At(QuestGroupRules::Tuning const& tuning) const
    {
        Verdicts verdicts;
        for (std::vector<QuestGroupRules::Member> const& group : built)
        {
            std::size_t joined = 0;
            std::size_t stay = 0;
            for (std::size_t m = 0; m < group.size(); ++m)
            {
                std::vector<QuestGroupRules::Member> others = group;
                others.erase(others.begin() + static_cast<std::ptrdiff_t>(m));
                stay += QuestGroupRules::Stays(group[m], tuning, group.size()) ? 1 : 0;
                joined +=
                    QuestGroupRules::Join(group[m], false, others, tuning) == QuestGroupRules::Answer::Join ? 1 : 0;
            }
            ++verdicts.groups;
            verdicts.members += group.size();
            verdicts.joins += joined;
            verdicts.formed += joined ? 1 : 0;
            verdicts.stays += stay;
            verdicts.whole += stay == group.size() ? 1 : 0;
        }
        return verdicts;
    }

    double JoinPercent(QuestGroupRules::Tuning const& tuning) const
    {
        Verdicts const verdicts = At(tuning);
        return Percent(verdicts.joins, verdicts.members);
    }

    std::string Text(QuestGroupRules::Tuning const& tuning) const
    {
        auto const [groups, members, joins, formed, stays, whole] = At(tuning);
        std::vector<float> sorted = ratios;
        std::sort(sorted.begin(), sorted.end());
        auto const at = [&sorted](std::size_t quarter)
        { return sorted.empty() ? 0.0 : static_cast<double>(sorted[(sorted.size() - 1) * quarter / 4]); };
        char text[224];
        std::snprintf(text, sizeof(text),
                      "%3zu groups, joins %3zu/%3zu (%5.1f %%), form %5.1f %%, stay %5.1f %%, all stay %5.1f %%, "
                      "shared/alone p25 %.2f p50 %.2f p75 %.2f",
                      groups, joins, members, Percent(joins, members), Percent(formed, groups), Percent(stays, members),
                      Percent(whole, groups), at(1), at(2), at(3));
        return text;
    }
};

struct GroupMemberData
{
    Snapshot bot;
    Goals::Situation situation;
    RouteContext context;
    std::uint32_t zone{0};
    // Its earnings per minute on its own route, as a group's plan projects them (a group of one), and the route's own
    // worth per minute (the pull read anew after each stop, which ranks choices)
    float aloneRate{0.0f};
    float routeRate{0.0f};
};

struct Groups
{
    TravelGraph const& graph;
    World const& world;
    NodeZones const& zones;
    GoalRoute::Depth depth;
    int repeats;
    std::size_t limit;

    std::size_t built{0};
    std::array<std::size_t, GroupRoute::MAX_MEMBERS + 1> bySize{};
    std::size_t members{0};
    std::size_t betterShared{0};
    double sharedRate{0.0};
    double aloneRate{0.0};
    double groupMicros{0.0};
    double singleMicros{0.0};
    double groupWorst{0.0};
    std::size_t mergedNeeds{0};
    std::size_t shares{0};
    // The one rule's verdicts (WS2b) on the groups built: recorded states hold no friendship
    std::size_t stayers{0};
    std::size_t wholeGroups{0};
    std::size_t joiners{0};
    std::size_t formable{0};
    std::size_t killStops{0};
    std::size_t doubledStops{0};
    double stayMinutes{0.0};
    double doubledMinutes{0.0};
    std::size_t oneStates{0};
    std::size_t oneDiffer{0};
    std::size_t aheadDiffer{0};  // logic cost LH22
    double aheadOldMicros{0.0};
    std::size_t coverWrong{0};
    std::size_t twinStates{0};
    std::size_t twinBelow{0};
    double twinShared{0.0};
    double twinAlone{0.0};
    std::vector<std::string> twinRows{};
    std::vector<std::string> rows{};
    std::vector<std::string> routes{};
    // WS18c: the join and stay tables
    std::array<std::size_t, OVERLAPS> pairsFound{};
    std::array<Tally, OVERLAPS> pairsAll{};
    std::array<Tally, OVERLAPS> pairsKill{};    // those whose shared plan has a kill stop, as they are
    std::array<Tally, OVERLAPS> pairsDanger{};  // the same pairs with a danger entry at that stop's node
    std::array<std::size_t, OVERLAPS> dangerWorked{};
    std::array<Tally, GroupRoute::MAX_MEMBERS + 1> sizes{};
    // Groups-2 GR2 (GR.4), with --far: per build the near route's worth and minutes beside the best far move's worth
    // per minute, with the far lane as the board passes a group's (FarDepth)
    struct FarFigures
    {
        float nearWorth{0.0f};
        float nearMinutes{0.0f};
        float farPerMinute{0.0f};  // 0: no far move
        bool beats{false};         // GroupRoute::Detail::FarBeatsNear on these figures
        bool takes{false};         // a group's plan leads with a far stop
        float planRate{0.0f};      // the plan's worth per minute as built with the far lane
    };
    std::vector<FarFigures> farLone{};    // per state: its group of one, the bot's own far lane
    std::vector<FarFigures> farGroups{};  // per group of the table
    std::vector<float> twinNearRatio{};   // a twin pair's near rate over the lone bot's
    std::vector<float> twinFarRatio{};    // a twin pair's far worth per minute over the lone bot's
    std::size_t twinFarChecked{0};
    std::size_t twinFarSame{0};  // the pair's comparison answers as the lone bot's does
    std::vector<std::string> farRows{};

    std::uint32_t ZoneAt(std::uint32_t map, float x, float y, float z) const
    {
        std::vector<std::uint32_t> const nearest = graph.NearestNodes(map, x, y, z, 1);
        return nearest.empty() ? 0 : zones.ZoneOf(nearest.front());
    }

    std::unique_ptr<GroupMemberData> Data(State const& state) const
    {
        auto data = std::make_unique<GroupMemberData>();
        data->bot = state.bot;
        TakeFixture::Answer(data->bot, world.index);
        data->zone = ZoneAt(data->bot.position.map, data->bot.position.x, data->bot.position.y, data->bot.position.z);
        Goals::Model const model = Goals::Prepare(data->bot, data->situation);
        data->context.quests = &world.index;
        data->context.weights = Goals::RouteWeightsFor(model);
        data->context.deadly = [](Place const&, std::uint8_t, std::uint8_t) { return false; };
        return data;
    }

    // The bot's own route and the mean microseconds of its builds
    std::pair<Goals::RoutePlan, double> Alone(GroupMemberData const& data) const
    {
        NodeRoute::Search const search = NodeSearch(graph, data.bot.route, RouteCostInputs{});
        std::pair<Goals::RoutePlan, double> out;
        auto const started = std::chrono::steady_clock::now();
        for (int r = 0; r < repeats; ++r)
        {
            NodeRoute::Meter meter;
            out.first =
                GoalRoute::Build(graph, world.nodes, search, data.bot, data.context, data.situation, {}, &meter, depth);
        }
        auto const took = std::chrono::steady_clock::now() - started;
        out.second =
            static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(took).count()) / 1000.0 / repeats;
        return out;
    }

    std::pair<GroupRoute::Plan, double> Together(std::vector<GroupMemberData const*> const& data, int times = 0,
                                                 GoalRoute::Depth const* with = nullptr) const
    {
        GoalRoute::Depth const& asked = with ? *with : depth;
        int const builds = times ? times : repeats;
        std::vector<GroupRoute::Member> list;
        for (GroupMemberData const* one : data)
            list.push_back({&one->bot, &one->context, &one->situation,
                            GroupRoute::MemberSearch(graph, one->bot.route, RouteCostInputs{}, data.size())});
        std::pair<GroupRoute::Plan, double> out;
        auto const started = std::chrono::steady_clock::now();
        for (int r = 0; r < builds; ++r)
        {
            NodeRoute::Meter meter;
            out.first = GroupRoute::Build(graph, world.nodes, list, asked, &meter);
        }
        auto const took = std::chrono::steady_clock::now() - started;
        out.second =
            static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(took).count()) / 1000.0 / builds;
        return out;
    }

    // Groups-2 GR2: the far lane as the board passes a group's (QuestGroupBoard): the zones, the first numbers and the
    // members' seen zones, held in `seen`
    GoalRoute::Depth FarDepth(std::vector<GroupMemberData const*> const& data, std::vector<std::uint32_t>& seen) const
    {
        GoalRoute::Depth far = depth;
        for (GroupMemberData const* one : data)
            seen.insert(seen.end(), one->situation.seenZones.begin(), one->situation.seenZones.end());
        std::sort(seen.begin(), seen.end());
        seen.erase(std::unique(seen.begin(), seen.end()), seen.end());
        far.zones = &zones;
        far.taste = &FarTaste::FIRST_NUMBERS;
        far.seenZones = seen;
        return far;
    }

    // Groups-2 GR2: a build's far figures. A group of one is the bot's own: its near route beside its best far route
    // (Goals::BestFarRoute, as AddFarRoute ranks it). A group's near route is its plan without the far lane, its far
    // move the plan a member's nearspent takes (the best far route), and its choice the plan with the far lane
    FarFigures FarOf(std::vector<GroupMemberData const*> const& data) const
    {
        std::vector<std::uint32_t> seen;
        GoalRoute::Depth const far = FarDepth(data, seen);
        FarFigures out;
        auto const leadsFar = [](GroupRoute::Plan const& plan)
        { return !plan.route.orders.empty() && plan.route.orders.front().stop == QuestStopKind::Far; };
        if (data.size() == 1)
        {
            GroupRoute::Plan const plan = Together(data, 1, &far).first;
            out.nearWorth = plan.route.worth;
            out.nearMinutes = plan.route.minutes;
            out.planRate = RouteRate(plan.route);
            if (Goals::RoutePlan const* best =
                    Goals::BestFarRoute(plan.route, data.front()->bot.race, data.front()->bot.level))
                out.farPerMinute = best->move.perMinute;
        }
        else
        {
            GroupRoute::Plan const nearOnly = Together(data, 1).first;
            out.nearWorth = nearOnly.route.worth;
            out.nearMinutes = nearOnly.route.minutes;
            GroupMemberData spentLead = *data.front();
            spentLead.situation.nearSpent = true;
            std::vector<GroupMemberData const*> spent = data;
            spent.front() = &spentLead;
            GroupRoute::Plan const forced = Together(spent, 1, &far).first;
            if (leadsFar(forced))
                out.farPerMinute = forced.route.move.perMinute;
            GroupRoute::Plan const plan = Together(data, 1, &far).first;
            out.takes = leadsFar(plan);
            out.planRate = RouteRate(plan.route);
        }
        out.beats = GroupRoute::Detail::FarBeatsNear(out.nearWorth, out.nearMinutes, out.farPerMinute);
        return out;
    }

    static std::string FarText(FarFigures const& far)
    {
        char text[160];
        std::snprintf(text, sizeof(text), "near %.2f quests in %.1f min (%.3f/min), far %.3f/min: beats %s, takes %s",
                      far.nearWorth, far.nearMinutes, far.nearMinutes > 0.0f ? far.nearWorth / far.nearMinutes : 0.0f,
                      far.farPerMinute, far.beats ? "yes" : "no", far.takes ? "yes" : "no");
        return text;
    }

    // Groups of one map, zone and side, by level: windows of 2, 3 and 4 distinct bots within the level gap
    std::vector<std::vector<GroupMemberData const*>> Form(std::vector<std::unique_ptr<GroupMemberData>> const& all,
                                                          std::size_t most) const
    {
        std::map<std::array<std::uint32_t, 3>, std::vector<GroupMemberData const*>> buckets;
        for (auto const& data : all)
            if (data->zone && data->bot.position.map != NORTHREND_MAP)
                buckets[{data->bot.position.map, data->zone, data->bot.team}].push_back(data.get());
        std::vector<std::vector<GroupMemberData const*>> groups;
        std::size_t next = 2;
        for (auto& [key, bucket] : buckets)
        {
            std::stable_sort(
                bucket.begin(), bucket.end(), [](GroupMemberData const* a, GroupMemberData const* b)
                { return a->bot.level != b->bot.level ? a->bot.level < b->bot.level : a->bot.bot < b->bot.bot; });
            std::vector<bool> used(bucket.size(), false);
            for (std::size_t first = 0; first < bucket.size(); ++first)
            {
                if (used[first])
                    continue;
                std::vector<GroupMemberData const*> group{bucket[first]};
                std::vector<std::size_t> taken{first};
                for (std::size_t i = first + 1; i < bucket.size() && group.size() < next; ++i)
                {
                    bool const same = std::any_of(group.begin(), group.end(), [&](GroupMemberData const* one)
                                                  { return one->bot.bot == bucket[i]->bot.bot; });
                    if (used[i] || same || bucket[i]->bot.level > bucket[first]->bot.level + GROUP_LEVEL_GAP)
                        continue;
                    group.push_back(bucket[i]);
                    taken.push_back(i);
                }
                if (group.size() < 2)
                    continue;
                for (std::size_t const i : taken)
                    used[i] = true;
                groups.push_back(std::move(group));
                next = next == GroupRoute::MAX_MEMBERS ? 2 : next + 1;
            }
        }
        // spread over the buckets when there are more than asked for
        if (groups.size() > most)
        {
            std::vector<std::vector<GroupMemberData const*>> spread;
            for (std::size_t i = 0; i < most; ++i)
                spread.push_back(std::move(groups[i * groups.size() / most]));
            return spread;
        }
        return groups;
    }

    Overlap OverlapOf(GroupMemberData const& a, GroupMemberData const& b) const
    {
        auto const needs = [this](GroupMemberData const& one)
        {
            GoalRoute::Listing const listing = GoalRoute::ListingOf(one.bot, one.context, one.situation, depth);
            return QuestFields::Needs(world.index, one.bot.quests, one.bot.team, listing.pricing,
                                      GroupRoute::MAX_MEMBERS, listing.notWorked);
        };
        bool kills = false;
        bool items = false;
        std::vector<QuestFields::Need> const theirs = needs(b);
        for (QuestFields::Need const& mine : needs(a))
            for (QuestFields::Need const& other : theirs)
            {
                if (mine.quest != other.quest || mine.objective != other.objective || mine.kind != other.kind)
                    continue;
                if (mine.kind == QuestFields::NeedKind::Kill)
                    kills = true;
                else if (QuestFields::KilledOrUsed(mine.kind) || mine.kind == QuestFields::NeedKind::Explore)
                    items = true;
            }
        if (kills && items)
            return Overlap::Both;
        return kills ? Overlap::Kills : items ? Overlap::Items : Overlap::None;
    }

    // A group built, into a row of the tables
    static void Count(Tally& tally, std::vector<GroupMemberData const*> const& data, GroupRoute::Plan const& plan,
                      std::vector<float> const& aloneRates)
    {
        std::vector<QuestGroupRules::Member> group;
        for (std::size_t m = 0; m < data.size(); ++m)
        {
            GroupRoute::MemberRoute const& route = plan.members[m].route;
            group.push_back(
                {{route.worth, route.minutes, route.idle},
                 {aloneRates[m], 1.0f},
                 data[m]->bot.level,
                 0,
                 data[m]->bot.traits ? TraitRules::Unit(*data[m]->bot.traits, TraitRules::Trait::Sociability) : 0.0f,
                 {}});
            if (aloneRates[m] > 0.0f)
                tally.ratios.push_back(MemberRate(route) / aloneRates[m]);
        }
        tally.built.push_back(std::move(group));
    }

    // WS18c: joins and stays by the pair's quest overlap, by a danger entry at a listed node and by group size
    void Tables(std::vector<std::unique_ptr<GroupMemberData>> const& all)
    {
        using Pair = std::array<GroupMemberData const*, 2>;
        std::array<std::vector<Pair>, OVERLAPS> found;
        for (std::size_t i = 0; i < all.size(); ++i)
            for (std::size_t j = i + 1; j < all.size(); ++j)
            {
                GroupMemberData const& a = *all[i];
                GroupMemberData const& b = *all[j];
                std::size_t const gap =
                    a.bot.level > b.bot.level ? a.bot.level - b.bot.level : b.bot.level - a.bot.level;
                if (!a.zone || a.bot.position.map == NORTHREND_MAP || a.bot.position.map != b.bot.position.map ||
                    a.zone != b.zone || a.bot.team != b.bot.team || a.bot.bot == b.bot.bot || gap > GROUP_LEVEL_GAP)
                    continue;
                found[static_cast<std::size_t>(OverlapOf(a, b))].push_back({&a, &b});
            }
        for (std::size_t c = 0; c < OVERLAPS; ++c)
        {
            pairsFound[c] = found[c].size();
            std::size_t const take = std::min(found[c].size(), TABLE_PAIRS);
            for (std::size_t n = 0; n < take; ++n)
            {
                Pair const& pair = found[c][n * found[c].size() / take];
                std::vector<GroupMemberData const*> const data{pair[0], pair[1]};
                GroupRoute::Plan const plan = Together(data, 1).first;
                if (plan.members.size() != 2)
                    continue;
                std::vector<float> const rates{pair[0]->aloneRate, pair[1]->aloneRate};
                Count(pairsAll[c], data, plan, rates);

                auto const kill = std::find_if(
                    plan.route.orders.begin(), plan.route.orders.end(),
                    [this, &pair](QuestOrder const& order)
                    {
                        return order.node &&
                               std::any_of(
                                   order.expected.begin(), order.expected.end(),
                                   [this, &pair](QuestOrderNeed const& need)
                                   { return GroupRoute::Detail::IsKill(world.index, need, pair[0]->bot.team); });
                    });
                if (kill == plan.route.orders.end())
                    continue;
                // above what either bot holds alone, read at the lower level
                std::uint32_t above = 0;
                for (GroupMemberData const* one : data)
                {
                    std::array<EliteQuest::Fighter, 1> const self{GoalRoute::FighterOf(one->bot)};
                    above = std::max(above, EliteQuest::FightStrength(self).Ours() + 1);
                }
                DangerNode const entry{kill->node, above, std::min(pair[0]->bot.level, pair[1]->bot.level)};
                std::array<GroupMemberData, 2> warned{*pair[0], *pair[1]};
                std::vector<float> warnedRates;
                bool usable = true;
                for (GroupMemberData& one : warned)
                {
                    std::vector<DangerNode>& danger = one.situation.remembered.danger;
                    std::erase_if(danger, [&entry](DangerNode const& old) { return old.node == entry.node; });
                    danger.push_back(entry);
                    GroupRoute::Plan const lone = Together({&one}, 1).first;
                    usable = usable && lone.members.size() == 1;
                    warnedRates.push_back(lone.members.size() == 1 ? MemberRate(lone.members.front().route) : 0.0f);
                }
                std::vector<GroupMemberData const*> const warnedData{&warned[0], &warned[1]};
                GroupRoute::Plan const together = Together(warnedData, 1).first;
                if (!usable || together.members.size() != 2)
                    continue;
                Count(pairsKill[c], data, plan, rates);
                Count(pairsDanger[c], warnedData, together, warnedRates);
                dangerWorked[c] += std::any_of(together.route.orders.begin(), together.route.orders.end(),
                                               [&entry](QuestOrder const& order) { return order.node == entry.node; })
                                       ? 1
                                       : 0;
            }
        }
        for (std::vector<GroupMemberData const*> const& group : Form(all, TABLE_GROUPS))
        {
            GroupRoute::Plan const plan = Together(group, 1).first;
            if (plan.members.size() != group.size())
                continue;
            std::vector<float> rates;
            for (GroupMemberData const* one : group)
                rates.push_back(one->aloneRate);
            Count(sizes[group.size()], group, plan, rates);
        }
    }

    void PrintTables() const
    {
        QuestGroupRules::Tuning const tuning;
        std::printf(
            "groups: join and stay tables (default tuning: pair bonus %u %%, join step %u %%, fourth step %u %%; "
            "joins: "
            "each member asked as the newcomer to the others, %% of asks; form: groups with such a join)\n",
            tuning.PairBonusPercent, tuning.JoinStepPercent, tuning.FourthStepPercent);
        for (std::size_t c = 0; c < OVERLAPS; ++c)
            std::printf("groups: pairs %-5s (%4zu found)  no danger added:  %s\n", OVERLAP_NAMES[c], pairsFound[c],
                        pairsAll[c].Text(tuning).c_str());
        for (std::size_t c = 0; c < OVERLAPS; ++c)
        {
            std::printf("groups: pairs %-5s with a kill stop, as is:       %s\n", OVERLAP_NAMES[c],
                        pairsKill[c].Text(tuning).c_str());
            std::printf("groups: pairs %-5s with a kill stop, danger there: %s; node worked by %zu\n", OVERLAP_NAMES[c],
                        pairsDanger[c].Text(tuning).c_str(), dangerWorked[c]);
        }
        for (std::size_t size = 2; size < sizes.size(); ++size)
            std::printf("groups: size %zu: %s\n", size, sizes[size].Text(tuning).c_str());

        // WS18c: the sweep of the pair bonus and the fourth step at the default join step. The pick: the least pair
        // bonus at which every pair with overlap, and every pair with a danger entry at its kill stop, joins in most
        // asks (over half); the fourth step is read off the sizes
        std::printf(
            "groups: sweep, join %% of asks: pairs none kills items both | danger there none kills items both "
            "| size 2 3 4\n");
        std::optional<std::uint32_t> pick;
        for (std::uint32_t const bonus : {0u, 5u, 10u, 15u, 20u, 25u, 30u})
            for (std::uint32_t const fourth : {5u, 10u, 20u})
            {
                QuestGroupRules::Tuning swept = tuning;
                swept.PairBonusPercent = bonus;
                swept.FourthStepPercent = fourth;
                std::string line =
                    "groups: sweep bonus " + std::to_string(bonus) + " fourth " + std::to_string(fourth) + ":";
                bool most = true;
                char cell[16];
                for (std::size_t c = 0; c < OVERLAPS; ++c)
                {
                    double const joins = pairsAll[c].JoinPercent(swept);
                    most = most && (c == static_cast<std::size_t>(Overlap::None) || joins > 50.0);
                    std::snprintf(cell, sizeof(cell), " %5.1f", joins);
                    line += cell;
                }
                line += " |";
                for (std::size_t c = 0; c < OVERLAPS; ++c)
                {
                    double const joins = pairsDanger[c].JoinPercent(swept);
                    most = most && (pairsDanger[c].built.empty() || joins > 50.0);
                    std::snprintf(cell, sizeof(cell), " %5.1f", joins);
                    line += cell;
                }
                line += " |";
                for (std::size_t size = 2; size < sizes.size(); ++size)
                {
                    std::snprintf(cell, sizeof(cell), " %5.1f", sizes[size].JoinPercent(swept));
                    line += cell;
                }
                std::printf("%s%s\n", line.c_str(), most ? " (overlap and danger join in most)" : "");
                if (most && !pick)
                    pick = bonus;
            }
        if (pick)
            std::printf(
                "groups: pick: PairBonusPercent %u, the least at which pairs with overlap or danger join in most "
                "asks\n",
                *pick);
        else
            std::printf(
                "groups: pick: no pair bonus of the sweep makes pairs with overlap or danger join in most asks\n");
    }

    void Doubled(GroupRoute::Plan const& plan)
    {
        for (QuestOrder const& order : plan.route.orders)
        {
            bool kill = false;
            bool doubled = false;
            for (std::size_t i = 0; i < order.expected.size(); ++i)
            {
                QuestOrderNeed const& need = order.expected[i];
                if (!GroupRoute::Detail::IsKill(world.index, need, orderTeam))
                    continue;
                kill = true;
                for (std::size_t j = i + 1; j < order.expected.size(); ++j)
                {
                    QuestOrderNeed const& other = order.expected[j];
                    doubled = doubled || (other.quest == need.quest && other.objective == need.objective &&
                                          !(other.members & need.members));
                }
            }
            if (!kill)
                continue;
            ++killStops;
            stayMinutes += order.pricedMinutes;
            if (doubled)
            {
                ++doubledStops;
                doubledMinutes += order.pricedMinutes;
            }
        }
    }

    std::uint8_t orderTeam{0};  // the side the group being read is of

    static std::string StopsText(GroupRoute::MemberRoute const& route)
    {
        std::string out;
        char number[32];
        for (std::size_t s = 0; s < route.stops.size(); ++s)
        {
            std::snprintf(number, sizeof(number), "%s%.2f%s", s ? " " : "", route.stops[s],
                          s < route.help.size() && route.help[s] ? "h" : "");
            out += number;
        }
        return out;
    }

    static float MemberRate(GroupRoute::MemberRoute const& route)
    {
        return route.minutes > 0.0f ? route.worth / route.minutes : 0.0f;
    }

    // A state beside a copy of itself at its place (another guid, the same log and prices): each does what it would
    // alone with shared kills, so each gets at least its own route's worth per minute
    void Twins(std::vector<State> const& states, std::vector<std::unique_ptr<GroupMemberData>> const& all,
               std::vector<Goals::RoutePlan> const& alones)
    {
        for (std::size_t i = 0; i < states.size(); ++i)
        {
            if (all[i]->bot.position.map == NORTHREND_MAP)
                continue;
            State copy = states[i];
            copy.bot.bot += TWIN_GUID;
            std::unique_ptr<GroupMemberData> const twin = Data(copy);
            GroupRoute::Plan const plan = Together({all[i].get(), twin.get()}, 1).first;
            if (plan.members.size() != 2)
                continue;
            ++twinStates;
            // Groups-2 GR2: the pair's far figures against the lone bot's, the units' check
            if (i < farLone.size())
            {
                FarFigures const& lone = farLone[i];
                FarFigures const pairFar = FarOf({all[i].get(), twin.get()});
                float const loneNear = lone.nearMinutes > 0.0f ? lone.nearWorth / lone.nearMinutes : 0.0f;
                if (loneNear > 0.0f && pairFar.nearMinutes > 0.0f)
                    twinNearRatio.push_back(pairFar.nearWorth / pairFar.nearMinutes / loneNear);
                if (lone.farPerMinute > 0.0f && pairFar.farPerMinute > 0.0f)
                    twinFarRatio.push_back(pairFar.farPerMinute / lone.farPerMinute);
                ++twinFarChecked;
                twinFarSame += pairFar.beats == lone.beats ? 1 : 0;
            }
            float const own = all[i]->aloneRate;
            bool below = false;
            for (GroupRoute::MemberShare const& share : plan.members)
            {
                float const mine = MemberRate(share.route);
                twinShared += mine;
                twinAlone += own;
                below = below || mine < own * (1.0f - TWIN_TOLERANCE);
            }
            if (!below)
                continue;
            ++twinBelow;
            if (twinRows.size() >= TWIN_ROWS * 4)
                continue;
            char text[160];
            std::snprintf(text, sizeof(text), "twin of bot %llu level %u: shared %.3f/min and %.3f/min, alone %.3f/min",
                          static_cast<unsigned long long>(all[i]->bot.bot), static_cast<unsigned>(all[i]->bot.level),
                          MemberRate(plan.members[0].route), MemberRate(plan.members[1].route), own);
            twinRows.push_back(text);
            twinRows.push_back("  shared: " + PlanColumns(plan.route));
            twinRows.push_back("  member stops: " + StopsText(plan.members[0].route) + " | " +
                               StopsText(plan.members[1].route));
            twinRows.push_back("  alone:  " + PlanColumns(alones[i]));
        }
    }

    static std::string GroupCanon(GroupRoute::Plan const& plan)
    {
        std::string text = Canon(plan.route);
        for (GroupRoute::MemberShare const& share : plan.members)
        {
            Goals::RoutePlan own;
            own.orders = share.route.orders;
            own.worth = share.route.worth;
            own.minutes = share.route.minutes;
            text += Canon(own);
        }
        return text;
    }

    std::string FarPlace(Goals::RoutePlan const& route) const
    {
        Goals::RoutePlan const* best = nullptr;
        for (Goals::RoutePlan const& far : route.farRoutes)
            if (!far.orders.empty() && (!best || RouteRate(far) > RouteRate(*best)))
                best = &far;
        if (!best)
            return "-";
        QuestOrder const& order = best->orders.front();
        std::uint32_t const zone = order.mapId == NORTHREND_MAP ? 0 : ZoneAt(order.mapId, order.x, order.y, order.z);
        char text[96];
        std::snprintf(text, sizeof(text), "node %u map %u zone %u walk %.1f min, %.3f/min",
                      order.mapId == NORTHREND_MAP ? 0 : order.node, order.mapId, zone, order.walkMinutes,
                      RouteRate(*best));
        return text;
    }

    void Run(std::vector<State> const& states)
    {
        std::vector<std::unique_ptr<GroupMemberData>> all;
        for (State const& state : states)
            all.push_back(Data(state));
        // A group of one is the bot's own route, on every recorded state
        std::vector<Goals::RoutePlan> alones;
        for (auto const& data : all)
        {
            ++oneStates;
            alones.push_back(Alone(*data).first);
            GroupRoute::Plan const one = Together({data.get()}).first;
            oneDiffer += Canon(one.route, false) == Canon(alones.back(), false) ? 0 : 1;
            data->aloneRate = one.members.size() == 1 ? MemberRate(one.members.front().route) : 0.0f;
            data->routeRate = RouteRate(alones.back());
            if (depth.farPlaces)
                farLone.push_back(FarOf({data.get()}));
        }
        Twins(states, all, alones);
        Tables(all);
        for (std::vector<GroupMemberData const*> const& group : Form(all, limit))
        {
            auto const [plan, micros] = Together(group);
            if (plan.members.size() != group.size())
                continue;
            // Logic cost LH22: the group's build against the look ahead over every field (no far hand-ins here)
            GoalRoute::Depth every = depth;
            every.aheadEveryField = true;
            auto const [old, oldMicros] = Together(group, 0, &every);
            aheadDiffer += GroupCanon(old) == GroupCanon(plan) ? 0 : 1;
            aheadOldMicros += oldMicros;
            ++built;
            ++bySize[group.size()];
            mergedNeeds += plan.mergedNeeds;
            orderTeam = group.front()->bot.team;
            Doubled(plan);
            groupMicros += micros;
            double const perMember = micros / static_cast<double>(group.size());
            groupWorst = std::max(groupWorst, perMember);
            float const together = RouteRate(plan.route);
            char text[256];
            std::snprintf(text, sizeof(text),
                          "group %zu: map %u zone %u side %u size %zu, %zu stops %.2f quests in %.1f min (%.3f/min), "
                          "merged needs %zu, build %.0f us per member",
                          built, group.front()->bot.position.map, group.front()->zone,
                          static_cast<unsigned>(group.front()->bot.team), group.size(), plan.route.orders.size(),
                          plan.route.worth, plan.route.minutes, together, plan.mergedNeeds, perMember);
            rows.push_back(text);
            // WS3a: the elite and group quests the party's fight strength lists, and those offered with their slots
            std::string elite = "  elite listed:";
            for (std::uint32_t const quest : plan.eliteListed)
                elite += " " + std::to_string(quest);
            elite += plan.eliteListed.empty() ? " none; offered:" : "; offered:";
            for (Goals::EliteOffer const& offer : plan.route.eliteOffers)
                elite += " " + std::to_string(offer.quest) + " (" + std::to_string(offer.slots) + " slots)";
            rows.push_back(elite + (plan.route.eliteOffers.empty() ? " none" : ""));
            double singles = 0.0;
            std::vector<QuestGroupRules::Member> verdicts;
            for (std::size_t m = 0; m < group.size(); ++m)
            {
                GroupRoute::MemberShare const& share = plan.members[m];
                auto const [alone, aloneMicros] = Alone(*group[m]);
                singles += aloneMicros;
                singleMicros += aloneMicros;
                ++members;
                shares += share.shares.size();
                coverWrong += share.route.orders.size() == plan.route.orders.size() ? 0 : 1;
                float const mine = share.route.minutes > 0.0f ? share.route.worth / share.route.minutes : 0.0f;
                float const own = group[m]->aloneRate;
                sharedRate += mine;
                aloneRate += own;
                betterShared += mine > own ? 1 : 0;
                std::size_t const helps =
                    static_cast<std::size_t>(std::count(share.route.help.begin(), share.route.help.end(), true));
                std::snprintf(text, sizeof(text),
                              "  bot %llu level %u: shared %.3f/min (%zu help stops), alone %.3f/min (%zu stops, route "
                              "%.3f/min), %zu shares",
                              static_cast<unsigned long long>(group[m]->bot.bot),
                              static_cast<unsigned>(group[m]->bot.level), mine, helps, own, alone.orders.size(),
                              group[m]->routeRate, share.shares.size());
                rows.push_back(text);
                rows.push_back("    stops " + StopsText(share.route) + "; alone " + PlanColumns(alone));
                verdicts.push_back({{share.route.worth, share.route.minutes, share.route.idle},
                                    {own, 1.0f},
                                    group[m]->bot.level,
                                    0,
                                    group[m]->bot.traits
                                        ? TraitRules::Unit(*group[m]->bot.traits, TraitRules::Trait::Sociability)
                                        : 0.0f,
                                    {}});
            }
            Verdicts(verdicts);
            std::snprintf(text, sizeof(text),
                          "  single build %.0f us per member; far: ", singles / static_cast<double>(group.size()));
            rows.push_back(text + FarPlace(plan.route));
            routes.push_back("route " + std::to_string(built) + ": " + PlanColumns(plan.route));
            if (depth.farPlaces)
            {
                farGroups.push_back(FarOf(group));
                farRows.push_back("far group " + std::to_string(built) + " size " + std::to_string(group.size()) +
                                  ": " + FarText(farGroups.back()));
            }
        }
    }

    // Per member: its stay test, and the answer had it been the one to join the others
    void Verdicts(std::vector<QuestGroupRules::Member> const& group)
    {
        QuestGroupRules::Tuning const tuning;
        std::string line = "  verdicts:";
        std::size_t stay = 0;
        std::size_t join = 0;
        for (std::size_t m = 0; m < group.size(); ++m)
        {
            std::vector<QuestGroupRules::Member> others = group;
            others.erase(others.begin() + static_cast<std::ptrdiff_t>(m));
            bool const stays = QuestGroupRules::Stays(group[m], tuning, group.size());
            QuestGroupRules::Answer const answer = QuestGroupRules::Join(group[m], false, others, tuning);
            stay += stays ? 1 : 0;
            join += answer == QuestGroupRules::Answer::Join ? 1 : 0;
            line += std::string(m ? " |" : "") + (stays ? " stays" : " leaves (rate)") + ", as newcomer " +
                    QuestGroupRules::Word(answer);
        }
        stayers += stay;
        wholeGroups += stay == group.size() ? 1 : 0;
        joiners += join;
        formable += join ? 1 : 0;
        rows.push_back(line);
    }

    void Print() const
    {
        std::size_t const sharable = static_cast<std::size_t>(
            std::count_if(world.index.quests.begin(), world.index.quests.end(),
                          [](QuestRecord const& quest) { return (quest.flags & QuestFlag::SHAREABLE) != 0; }));
        std::printf(
            "\ngroups: %zu (of 2: %zu, of 3: %zu, of 4: %zu); quests in the index with the shareable bit %zu%s\n",
            built, bySize[2], bySize[3], bySize[4], sharable,
            sharable ? "" : " (a fixture older than the bit: no share takes)");
        for (std::string const& line : rows)
            std::printf("%s\n", line.c_str());
        for (std::string const& line : routes)
            std::printf("%s\n", line.c_str());
        double const count = static_cast<double>(std::max<std::size_t>(members, 1));
        double const groupCount = static_cast<double>(std::max<std::size_t>(built, 1));
        std::printf(
            "groups: %zu members, earned per minute %.3f shared against %.3f alone (mean), %zu better shared; %zu "
            "needs merged, %zu shares\n",
            members, sharedRate / count, aloneRate / count, betterShared, mergedNeeds, shares);
        std::printf(
            "groups: verdicts: %zu of %zu members stay, %zu of %zu groups hold every member; %zu members join the "
            "others, %zu groups form by such a join\n",
            stayers, members, wholeGroups, built, joiners, formable);
        std::printf("groups: build %.0f us per member mean (%.0f worst), single build %.0f us; %.0f us per group\n",
                    groupMicros / count, groupWorst, singleMicros / count, groupMicros / groupCount);
        std::printf(
            "groups: stays counted twice (one kill objective in two needs of different members) on %zu of %zu kill "
            "stops, %.1f of %.1f priced minutes\n",
            doubledStops, killStops, doubledMinutes, stayMinutes);
        std::printf("groups: a group of one against the bot's own route: %zu of %zu states differ\n", oneDiffer,
                    oneStates);
        std::printf(
            "groups: twins (a state beside a copy of itself): %zu of %zu below alone; earned per minute %.3f "
            "shared against %.3f alone (mean)\n",
            twinBelow, twinStates, twinShared / std::max(1.0, 2.0 * twinStates),
            twinAlone / std::max(1.0, 2.0 * twinStates));
        for (std::string const& line : twinRows)
            std::printf("%s\n", line.c_str());
        PrintFar();
        PrintTables();
    }

    // Groups-2 GR2 (GR.4): the far choice of the groups beside the lone bots' by the same comparison
    // (GroupRoute::Detail::FarBeatsNear), and the units: a twin pair's figures over the lone bot's
    void PrintFar() const
    {
        if (!depth.farPlaces)
            return;
        auto const count = [](std::vector<FarFigures> const& figures, auto const& test)
        { return static_cast<std::size_t>(std::count_if(figures.begin(), figures.end(), test)); };
        auto const share = [](std::size_t part, std::size_t whole)
        { return whole ? 100.0 * static_cast<double>(part) / static_cast<double>(whole) : 0.0; };
        auto const hasFar = [](FarFigures const& far) { return far.farPerMinute > 0.0f; };
        auto const beats = [](FarFigures const& far) { return far.beats; };
        auto const takes = [](FarFigures const& far) { return far.takes; };
        std::size_t const loneFar = count(farLone, beats);
        std::size_t const groupTakes = count(farGroups, takes);
        double nearRates = 0.0;
        double planRates = 0.0;
        for (FarFigures const& far : farGroups)
        {
            nearRates += far.nearMinutes > 0.0f ? far.nearWorth / far.nearMinutes : 0.0f;
            planRates += far.planRate;
        }
        double const groups = static_cast<double>(std::max<std::size_t>(farGroups.size(), 1));
        std::printf(
            "groups far (GR2): lone states %zu, with a far move %zu, far beats near %zu (%.1f %%); groups %zu, with "
            "a far move %zu, far beats near %zu, taking a far route %zu of %zu (%.1f %%) beside lone far %.1f %%; "
            "group plan %.3f/min mean against near %.3f/min\n",
            farLone.size(), count(farLone, hasFar), loneFar, share(loneFar, farLone.size()), farGroups.size(),
            count(farGroups, hasFar), count(farGroups, beats), groupTakes, farGroups.size(),
            share(groupTakes, farGroups.size()), share(loneFar, farLone.size()), planRates / groups,
            nearRates / groups);
        auto const [nearMedian, nearP90] = MedianP90(twinNearRatio);
        auto const [farMedian, farP90] = MedianP90(twinFarRatio);
        std::printf(
            "groups far units (twins over the lone bot): near rate median %.3f p90 %.3f of %zu; far per minute "
            "median %.3f p90 %.3f of %zu; the same comparison's answer %zu of %zu\n",
            nearMedian, nearP90, twinNearRatio.size(), farMedian, farP90, twinFarRatio.size(), twinFarSame,
            twinFarChecked);
        std::size_t printed = 0;
        for (std::size_t i = 0; i < farLone.size() && printed < FAR_LONE_ROWS; ++i)
            if (farLone[i].farPerMinute > 0.0f)
            {
                ++printed;
                std::printf("far lone state %zu: %s\n", i, FarText(farLone[i]).c_str());
            }
        for (std::string const& line : farRows)
            std::printf("%s\n", line.c_str());
    }

    void Checks() const
    {
        Check(oneDiffer == 0 && oneStates > 0, "a group of one is the bot's own route on every state");
        std::printf(
            "groups (logic cost LH22): old look ahead: %zu of %zu group plans differ, %.0f us per build "
            "against %.0f\n",
            aheadDiffer, built, aheadOldMicros / std::max<std::size_t>(1, built),
            groupMicros / std::max<std::size_t>(1, built));
        Check(aheadDiffer == 0 && built > 0, "logic cost LH22: a group's plan is the same over every field");
        Check(coverWrong == 0, "every member's projection covers every stop");
    }
};

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 4)
    {
        std::printf(
            "usage: quest-route-bench-selftest <repo> <dbc> <graph> [--fixture <file> --states <file>] "
            "[--repeats N] [--seed S] [--per-state <file>] [--far N] [--depth live] [--gates <dir>] "
            "[--draw M]... [--bots N] [--groups N] [--index <file>]\n");
        return 2;
    }
    std::filesystem::path const root = argv[1];
    std::filesystem::path const dbcDir = argv[2];
    std::filesystem::path const graphDir = argv[3];
    std::filesystem::path fixturePath;
    std::filesystem::path statesPath;
    std::filesystem::path perStatePath;
    std::filesystem::path indexPath;
    std::filesystem::path gatesDir;  // the portal links' gates (tests/PortalGateFiles.h); none: every portal open
    int repeats = 0;
    std::uint32_t seed = DEFAULT_SEED;
    Switches switches;
    std::vector<float> drawMargins;
    std::vector<std::string> drawNames;
    std::size_t drawBots = DRAW_BOTS;
    std::size_t groupLimit = 0;
    for (int i = 4; i + 1 < argc; i += 2)
    {
        std::string const option = argv[i];
        if (option == "--fixture")
            fixturePath = argv[i + 1];
        else if (option == "--states")
            statesPath = argv[i + 1];
        else if (option == "--repeats")
            repeats = std::max(1, std::atoi(argv[i + 1]));
        else if (option == "--seed")
            seed = static_cast<std::uint32_t>(std::strtoul(argv[i + 1], nullptr, 10));
        else if (option == "--per-state")
            perStatePath = argv[i + 1];
        else if (option == "--index")
            indexPath = argv[i + 1];
        else if (option == "--gates")
            gatesDir = argv[i + 1];
        else if (option == "--switch" && !switches.Add(argv[i + 1]))
        {
            std::printf("quest-route-bench-selftest: no switch %s\n", argv[i + 1]);
            return 2;
        }
        else if (option == "--bound" && !switches.Bound(argv[i + 1]))
        {
            std::printf("quest-route-bench-selftest: --bound wants minutes above 0\n");
            return 2;
        }
        else if (option == "--firsts" && !switches.Firsts(argv[i + 1]))
        {
            std::printf("quest-route-bench-selftest: --firsts wants 1 to %lu first stops\n", MAX_FIRSTS);
            return 2;
        }
        else if (option == "--tie" && !switches.Tie(argv[i + 1]))
        {
            std::printf("quest-route-bench-selftest: --tie wants a margin of at least 0 and below 1\n");
            return 2;
        }
        else if (option == "--far" && !switches.Far(argv[i + 1]))
        {
            std::printf("quest-route-bench-selftest: --far wants 1 to 9 far places\n");
            return 2;
        }
        else if (option == "--depth" && !switches.Live(argv[i + 1]))
        {
            std::printf("quest-route-bench-selftest: --depth takes live\n");
            return 2;
        }
        else if (option == "--draw")
        {
            float const margin = std::strtof(argv[i + 1], nullptr);
            if (!(margin > 0.0f && margin < 1.0f))
            {
                std::printf("quest-route-bench-selftest: --draw wants a margin above 0 and below 1\n");
                return 2;
            }
            drawMargins.push_back(margin);
            drawNames.emplace_back(argv[i + 1]);
        }
        else if (option == "--bots")
            drawBots = static_cast<std::size_t>(std::max(1, std::atoi(argv[i + 1])));
        else if (option == "--groups")
            groupLimit = static_cast<std::size_t>(std::max(0, std::atoi(argv[i + 1])));
    }
    if (fixturePath.empty() != statesPath.empty())
    {
        std::printf("quest-route-bench-selftest: --fixture and --states go together\n");
        return 2;
    }
    bool const real = !fixturePath.empty();

    Completeness();
    TravelGraph graph;
    TravelGraphSql::LoadInfo info;
    std::string error;
    TravelGraphSql::PortalGateOf gates;
    if (!gatesDir.empty() && !(gates = PortalGateFiles::Load(gatesDir, dbcDir, error)))
    {
        std::printf("quest-route-bench-selftest: %s\n", error.c_str());
        return 2;
    }
    if (!TravelGraphSql::Load(root, dbcDir, graph, info, error, graphDir, {}, {}, gates))
    {
        std::printf("quest-route-bench-selftest: graph load failed: %s\n", error.c_str());
        return 2;
    }
    if (!NodeSearch(graph, TravelRoute::Snapshot{}, RouteCostInputs{}))
    {
        std::printf("quest-route-bench-selftest: the graph loaded is not ready for searches\n");
        return 2;
    }

    Gen gen{std::mt19937(seed)};
    BenchFixture::Fixture generated = Generate(gen, graph);
    Roundtrip(generated);

    BenchFixture::Fixture fixture;
    if (real)
    {
        std::string bytes;
        if (!ReadFile(fixturePath, bytes) || !BenchFixture::Read(bytes, fixture, error))
        {
            std::printf("quest-route-bench-selftest: fixture %s: %s\n", fixturePath.string().c_str(),
                        error.empty() ? "cannot read" : error.c_str());
            return 2;
        }
    }
    else
        fixture = std::move(generated);
    std::vector<BenchFixture::Count> const counts = BenchFixture::CountsOf(fixture);
    std::size_t const respawnsScaled = switches.Respawns(fixture);
    NodeTargetBuildRow const nodeBuild = fixture.nodeBuild;
    auto const buildStart = std::chrono::steady_clock::now();
    World const world = Built(std::move(fixture));
    long long const buildMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - buildStart).count();
    if (!indexPath.empty())
    {
        bool const written = WriteIndex(indexPath, world.index);
        std::printf("quest-route-bench-selftest: index of %zu quests %s %s\n", world.index.quests.size(),
                    written ? "written to" : "not written to", indexPath.string().c_str());
        return written && !failed ? 0 : 1;
    }
    std::string const refusal = world.nodes.Refusal(graph.NodeCount(), graph.RoundName(), [&graph](std::uint32_t id)
                                                    { return graph.IndexOfId(id) != TravelGraph::NO_NODE; });
    if (!refusal.empty())
    {
        std::printf("quest-route-bench-selftest: the node targets %s (graph %s) are refused: %s\n",
                    nodeBuild.build.c_str(), nodeBuild.graphTag.c_str(), refusal.c_str());
        return 2;
    }

    std::vector<State> states;
    if (real)
    {
        if (!ReadStates(statesPath, states, error))
        {
            std::printf("quest-route-bench-selftest: states: %s\n", error.c_str());
            return 2;
        }
    }
    else
        states = GeneratedStates(gen, world.index);

    TravelGraphStats const& graphStats = graph.Stats();
    NodeTargetsStats const& nodeStats = world.nodes.Stats();
    std::printf("bench: fixture=%s states=%zu (%s) seed=%u repeats=%d\n",
                real ? fixturePath.string().c_str() : "generated", states.size(),
                real ? statesPath.string().c_str() : "generated", seed,
                repeats ? repeats : (real ? FIXTURE_REPEATS : GENERATED_REPEATS));
    std::printf("fixture format %u:", BenchFixture::FORMAT);
    for (std::size_t i = 0; i < counts.size(); ++i)
        std::printf("%s %llu %s", i ? "," : "", static_cast<unsigned long long>(counts[i].value), counts[i].name);
    std::printf(
        "\nnode targets %s: navmesh %s, graph %s of %u nodes, reach %u yd, world %s, %u rows\n"
        "built in %lld ms: index %u quests, %u places, %u objectives, %u camps; node targets %u nodes with members, "
        "%u members, %u supplies, %u spawns without a node, %u spawn rows without a spawn\n",
        nodeBuild.build.c_str(), nodeBuild.navmesh.c_str(), nodeBuild.graphTag.c_str(), nodeBuild.graphNodes,
        static_cast<unsigned>(nodeBuild.reachYards), nodeBuild.worldFingerprint.c_str(), nodeBuild.rowCount, buildMs,
        world.index.stats.quests, world.index.stats.places, world.index.stats.objectives, world.index.stats.camps,
        nodeStats.nodes, nodeStats.members, nodeStats.supplies, nodeStats.spawnsWithoutNode,
        nodeStats.rowsWithoutSpawn);
    std::printf("graph: %s, %u nodes, %u links, parsed in %lld ms\n", graphDir.string().c_str(), graphStats.nodes,
                graphStats.links, static_cast<long long>(info.loadMs));
    if (gates)
        std::printf("graph: portal gates from %s: %zu portal links left out, %zu kept for one side or from a level\n",
                    gatesDir.string().c_str(), info.portalsLeftOut, info.portalsGated);
    std::printf(
        "assumptions: awareness's ground a stub that answers no (it counts the asks; the server asks "
        "Awareness::GroundAt once per node with an offer, so its offers cost more); takeable modelled by "
        "TakeFixture; weights from the default model; no unlock bonus; upgrades and money only as the states' "
        "columns give them; nothing given up or closed; "
        "route params default, no stuck edges, no flight maps; the bot's route state with no money, no known taxi "
        "node, no hearthstone, unmounted at 7 yd/s, no flying, transports allowed; the graph as its files hold it "
        "(the server leaves out the portal links the core cannot carry a bot over); each step's search a NodeSearch "
        "(TravelRoute::CostsFrom) as the planner job's; the parts are laps of one clock and the needs' timer, the "
        "route time this bench's clock around GoalRoute::Build\n");

    std::printf("switches:");
    for (std::string const& name : switches.names)
        std::printf(" %s", name.c_str());
    std::printf("%s; spawn respawn times scaled %zu; far places %zu%s\n", switches.names.empty() ? " none" : "",
                respawnsScaled, switches.depth.farPlaces, switches.live ? "; the planner job's depth" : "");

    std::optional<NodeZones> zones;
    if (!drawMargins.empty() || groupLimit || switches.live)
        zones = NodeZones::Build(graph, world.nodes, world.index);
    if (switches.live)
        switches.LiveZones(*zones);
    Bench bench{graph, world, repeats ? repeats : (real ? FIXTURE_REPEATS : GENERATED_REPEATS)};
    bench.switches = switches;
    if (switches.live)
        bench.zones = &*zones;
    if (!drawMargins.empty())
    {
        NodeZoneStats const& zoneStats = zones->Stats();
        std::printf("draw: node zones of %u nodes: %u from their quest places, %u from the nearest, %u without\n",
                    zoneStats.nodes, zoneStats.fromPlaces, zoneStats.fromNearest, zoneStats.without);
        bench.drawMargins = drawMargins;
        bench.drawNames = drawNames;
        bench.drawBots = drawBots;
        bench.zones = &*zones;
    }
    for (State const& state : states)
        bench.Measure(state);
    bench.Print();
    bench.PrintRound4();
    bench.PrintUnderWay();
    bench.PrintFar();
    bench.PrintDraws();
    bench.PrintPv8();
    bench.Checks();
    if (groupLimit)
    {
        Groups groups{
            graph,     world, *zones, switches.depth, repeats ? repeats : (real ? FIXTURE_REPEATS : GENERATED_REPEATS),
            groupLimit};
        groups.Run(states);
        groups.Print();
        groups.Checks();
    }
    if (!perStatePath.empty())
    {
        std::ofstream out(perStatePath, std::ios::binary);
        out << "bot\tlevel\theld\tsize\tus_mean\tus_worst\tstops\tworth\tminutes\troute_per_min\tfirst_per_min\tfirst_"
               "node\torders\tat_hand\tcompared\ttie\tunder_way\tuw_share\t"
               "key_first\tkey_per_min\tkey_tie\tkey_verdict\tfar\troutes\tnear_work\tpv8\n";
        for (std::string const& line : bench.perState)
            out << line << '\n';
        Check(static_cast<bool>(out), "the per-state lines are written to " + perStatePath.string());
    }
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
