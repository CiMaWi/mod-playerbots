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
//                              [--per-state <file>] [--switch <arm>]... [--tie <margin>]
// <graph> is a folder of graph update files (TravelGraphSql::Load). Without --fixture and --states: a generated gather,
// node rows over the given graph's nodes and generated logs (the manifest's run). The checks: the fixture's serializer
// lists every member of its structs and reads back what it wrote; the plan is the same with and without a meter; a
// timer gets each part once per build; the leaf parts (needs, search, list, offers, choose) sum to the route's time
// (this bench's own clock around the call) within a tenth; on round 4's states (states-round4.tsv) the plan finishes
// quest 15 and hands it in first, and no level 4 state goes to Goldshire first. --fixture is
// `playerbots planner benchfixture`'s file; --states a TSV:
//   bot level race class map x y z quests rewarded [money [upgrades [under_way]]]
// quests: id:status:c1:c2:c3:c4 joined by ',' (status as character_queststatus: 1 complete, 3 incomplete, 5 failed;
// c1-c4 its mobcount1-4); rewarded: ids joined by ','; '-' for none. Lines starting with '#' and the header are
// skipped. questing-3 QT27a: money in copper (Snapshot::money); upgrades quest:copper joined by ','
// (Snapshot::upgrades, the copper FillUpgrades would give); '-' or a missing column for none. questing-3 QT36b:
// under_way the stop the bot is walking to as word:node (field or hand_in; '-' or a missing column for none): a state
// with one is built once more with QT.25's key (NodeRoute::Ask::underWay; live since QT37), printed per state
// with the stop under way's value as a share of the best choice and the verdict (UnderWayVerdict). --per-state writes
// one TSV line per state: its route at the default depth (stops, worth, minutes, the orders) and its build time (mean
// and worst of the repeats). questing-3 QT33: then at_hand (1: a hand-in at hand was the first stop, no comparison) and
// compared, the whole routes compared for the first stop (NodeRoute::ComparedRoutes) as their worth at the common
// time joined by ',', the taken one marked '*' ('-' for none). questing-3 QT36b: then tie (the route's tie word), and
// for a state with a stop under way under_way, uw_share, key_first (word:node), key_per_min, key_tie and key_verdict
// ('-' for a state without). --switch varies one rough figure of the route's price
// over the error it may have (Switch below; repeatable); with a switch the round 4 marks are printed, not checked.
// --tie sets the tie's margin (NodeRoute::Ask::tieMargin), a share of the best (0.1 for 10 %; 0: the larger figure by
// any margin), at the first stop's choice and the whole routes' comparison; it counts as a switch. Without it the
// route's own margin (NodeRoute::TIE_MARGIN, questing-3 QT34) holds. questing-3 QT2b: --far N builds with N far places
// (GoalRoute::Depth::farPlaces; not a switch, the near route is today's and round 4's marks are checked): each state's
// near route is built once more without them and must be the same, stop by stop; --per-state's last column far lists
// the far places as node:map:zone:zone_rank:trip:stops:worth:minutes:per_min joined by ';' ('-' for none), and the
// print gives per far place its trip, its route's worth per minute, its zone's rank among the far zones by their
// nearest candidate's trip (a candidate's zone is that of the quest with the most of its worth,
// QuestRecord::zoneOrSort) and how often its route is the best far route. questing-4 QU15: --values <file> reads every
// held and takeable quest (the takes the route lists from the state's place) by QuestValue.h at half, one and two times
// the going rate, the same quest fresh and three quarters done, and every node a search from the state's place prices
// on its map by the rough walk (straight at run speed) beside the search's seconds; the file gets one TSV line per
// quest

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
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "ClassQuestJoin.h"
#include "GoalRoute.h"
#include "PlannerRouteCost.h"
#include "PortalGateFiles.h"
#include "QuestBenchFixture.h"
#include "QuestExecRules.h"
#include "QuestTakeFixture.h"
#include "QuestValue.h"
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
// questing-4 QU15: the going rate's factors read, and a rough walk off when it misses the search by more than half
constexpr std::array<float, 3> VALUE_RATES = {0.5f, 1.0f, 2.0f};
constexpr std::size_t VALUE_RATE_COUNT = VALUE_RATES.size();
constexpr float WALK_OFF_SHARE = 0.5f;
constexpr float AT_HAND_SECONDS = 1.0f;  // a node the search prices below this is where the bot stands: no ratio
constexpr std::uint32_t QUARTER = 4;
constexpr std::size_t FAR_RANKS = 4;  // a far place's zone: the nearest far zone, 2nd or 3rd, later, none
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
    gather.quests[5].objectives[0].talk = {TalkHow::Select, 2871, 2, 1, 77};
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
              read.gather.quests[5].objectives[0].talk.creature == 77,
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
        if (cols.size() < 10 || cols.size() > 13)
        {
            error = "line " + std::to_string(number) + ": " + std::to_string(cols.size()) + " columns, not 10 to 13";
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
                    error = "line " + std::to_string(number) + ": upgrade '" + entry + "' is not quest:copper";
                    return false;
                }
                bot.upgrades.emplace_back(static_cast<std::uint32_t>(std::stoul(f[0])),
                                          static_cast<std::uint32_t>(std::stoul(f[1])));
            }
        std::sort(bot.upgrades.begin(), bot.upgrades.end());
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

std::string Canon(Goals::RoutePlan const& plan)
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
    for (Goals::RoutePlan const& far : plan.farRoutes)
        out << "\nfar " << far.cutShort << '\n' << Canon(far);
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
        std::snprintf(number, sizeof(number), "%s%s:%u:%.2f:%.2f:%.2f:", i ? ";" : "", QuestOrderWordName(order.word),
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

// The q quantile of a list, the nearest rank (0 for none)
float QuantileOf(std::vector<float> values, float q)
{
    if (values.empty())
        return 0.0f;
    std::sort(values.begin(), values.end());
    float const rank = q * static_cast<float>(values.size() - 1);
    return values[std::min(values.size() - 1, static_cast<std::size_t>(std::lround(rank)))];
}

std::string ShareOf(std::size_t part, std::size_t whole)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f%%", whole ? 100.0 * static_cast<double>(part) / whole : 0.0);
    return text;
}

// questing-4 QU15: a quest just taken (one without credits to earn is ready at once), and one with a quarter of each
// counted objective left, rounded up (explores and uses keep their count)
QuestSlot FreshSlot(QuestRecord const& quest)
{
    QuestSlot slot;
    slot.quest = quest.id;
    if (!QuestFields::Detail::ObjectiveCredits(quest))
        slot.state = QuestPlan::SLOT_COMPLETE;
    return slot;
}

QuestSlot QuarterSlot(QuestRecord const& quest)
{
    QuestSlot slot = FreshSlot(quest);
    for (QuestObjective const& objective : quest.objectives)
    {
        std::uint32_t const count = std::max<std::uint32_t>(objective.count, 1);
        auto const done = static_cast<std::uint16_t>(count - (count + QUARTER - 1) / QUARTER);
        std::int32_t const item = objective.poiIndex - POI_FIRST_ITEM;
        if ((objective.kind == ObjectiveKind::Kill || objective.kind == ObjectiveKind::Object) &&
            objective.poiIndex >= 0 && objective.poiIndex < QuestPlan::KILL_SLOTS)
            slot.counters[static_cast<std::size_t>(objective.poiIndex)] = done;
        else if (objective.kind == ObjectiveKind::Item && item >= 0 && item < static_cast<std::int32_t>(QUEST_ITEMS))
            slot.items[static_cast<std::size_t>(item)] = done;
    }
    return slot;
}

std::size_t OffCount(std::vector<float> const& ratios)
{
    return static_cast<std::size_t>(std::count_if(
        ratios.begin(), ratios.end(), [](float ratio) { return std::fabs(ratio - 1.0f) > WALK_OFF_SHARE; }));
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

// questing-3 QT33: one arm of a rough figure. The price's own figures go through GoalRoute::Depth::rough (no bot sets
// it); the respawns scale the fixture's spawns before the world is built; the walks scale every reached node's
// seconds of each step's search (the at-hand reach, read from them as yards, too) and its bound
struct Switches
{
    GoalRoute::Depth depth{};
    float walk{1.0f};
    float respawn{1.0f};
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
        else if (name == "colour-alone")
            rough.colourAlone = true;
        else if (name == "money-out")
            rough.moneyCap = 0.0f;
        else if (name == "item-0.5" || name == "item-out")
            rough.itemCeiling = name == "item-out" ? 0.0f : 0.5f * Take::ITEM_CEILING_QUESTS;
        else if (name == "shares-10-60-30")
        {
            rough.takeShare = 0.1f;
            rough.creditsShare = 0.6f;
            rough.handInShare = 0.3f;
        }
        else if (name == "shares-thirds")
        {
            rough.takeShare = 1.0f / 3.0f;
            rough.creditsShare = 1.0f / 3.0f;
            rough.handInShare = 1.0f / 3.0f;
        }
        else
            return false;
        names.push_back(name);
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
    std::size_t farPlaceNear{0};   // a far place within the bound on the bot's map
    // questing-4 QU15 (--values): the quests' values, held and takeable apart
    struct ValueGroup
    {
        std::size_t listed{0};
        std::size_t skipped{0};    // the needs give it none: no value (red, listed, refused, a group's, no ender)
        std::size_t unknown{0};    // its work, or every ender, only on another map
        std::size_t worthless{0};  // a worth of 0 before any rate
        std::array<std::size_t, VALUE_RATE_COUNT> atZero{};
        std::vector<float> worths;
        std::vector<float> minutes;
        std::array<std::vector<float>, VALUE_RATE_COUNT> values{};
    };
    std::array<ValueGroup, 2> valueGroups{};  // held, takeable
    std::vector<float> freshMinutes{};
    std::vector<float> quarterMinutes{};
    std::array<std::vector<float>, VALUE_RATE_COUNT> freshValues{};
    std::array<std::vector<float>, VALUE_RATE_COUNT> quarterValues{};
    std::vector<float> walkRatios{};    // the rough walk over the search's seconds, every node priced on the map
    std::vector<float> pickedRatios{};  // the same for the nodes a quest's time left walked to first
    std::size_t pickedAtHand{0};
    std::size_t pickedUnpriced{0};  // beyond the search's bound or without a way
    std::vector<std::string> valueLines{};

    // A build with each step's search a NodeSearch over the bot's route snapshot (a job's) and awareness stubbed,
    // timed from outside
    Timed Run(Snapshot const& bot, GoalRoute::PartTimer const& timer, Meter* meter,
              GoalRoute::Depth const* depth = nullptr) const
    {
        NodeRoute::Search search = NodeSearch(graph, bot.route, RouteCostInputs{});
        if (switches.walk != 1.0f)
            search = [inner = std::move(search), walk = switches.walk](Place const& from, float boundSeconds)
            {
                bool const bounded = boundSeconds < TravelRoute::UNREACHED;
                TravelRoute::NodeCosts costs = inner(from, bounded ? boundSeconds / walk : boundSeconds);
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

    // questing-4 QU15: one quest's reading from the state's place, the log being this one slot
    QuestValue::Reading ReadSlot(QuestSlot const& slot, QuestRecord const& quest, Snapshot const& bot,
                                 QuestFields::Pricing const& pricing, QuestValue::Context const& where,
                                 float rate) const
    {
        std::array<QuestSlot, 1> const log = {slot};
        std::vector<QuestFields::Need> const needs =
            QuestFields::Needs(world.index, log, bot.team, pricing, bot.groupSize);
        return QuestValue::ReadingOf(quest, needs, where, bot.position, pricing, rate);
    }

    void Values(State const& state)
    {
        Snapshot bot = state.bot;
        TakeFixture::Answer(bot, world.index);
        Goals::Situation situation;
        Goals::Model const model = Goals::Prepare(bot, situation);
        RouteContext context;
        context.quests = &world.index;
        context.weights = Goals::RouteWeightsFor(model);
        QuestFields::Pricing const pricing = GoalRoute::PricingOf(bot, context, switches.depth);
        float const rate = QuestValue::RateOf(pricing);
        QuestValue::Context const where{world.index, world.nodes, graph, bot.team, NodeSearchSpeed(bot.route)};
        std::vector<std::uint32_t> picked;
        auto const note = [&](std::size_t group, QuestRecord const& quest, QuestValue::Reading const& reading)
        {
            ValueGroup& values = valueGroups[group];
            ++values.listed;
            bool const valued = reading.counted && reading.left.known && reading.worth > 0.0f;
            char const* status = !reading.counted      ? "skipped"
                                 : !reading.left.known ? "unknown"
                                 : !valued             ? "worthless"
                                                       : "valued";
            values.skipped += reading.counted ? 0 : 1;
            values.unknown += reading.counted && !reading.left.known ? 1 : 0;
            values.worthless += reading.counted && reading.left.known && !valued ? 1 : 0;
            float const minutes = reading.left.known ? reading.left.seconds / QuestValue::SECONDS_PER_MINUTE : -1.0f;
            std::array<float, VALUE_RATE_COUNT> at{};
            for (std::size_t r = 0; r < VALUE_RATE_COUNT; ++r)
                at[r] = QuestValue::ValueOf(reading.worth, reading.left, VALUE_RATES[r] * rate);
            float freshMin = -1.0f;
            float quarterMin = -1.0f;
            float freshValue = 0.0f;
            float quarterValue = 0.0f;
            if (valued)
            {
                values.worths.push_back(reading.worth);
                values.minutes.push_back(minutes);
                for (std::size_t r = 0; r < VALUE_RATE_COUNT; ++r)
                {
                    values.values[r].push_back(at[r]);
                    values.atZero[r] += at[r] <= 0.0f ? 1 : 0;
                }
                if (reading.left.node)
                    picked.push_back(reading.left.node);
                QuestValue::Reading const fresh = ReadSlot(FreshSlot(quest), quest, bot, pricing, where, rate);
                QuestValue::Reading const quarter = ReadSlot(QuarterSlot(quest), quest, bot, pricing, where, rate);
                if (fresh.counted && fresh.left.known && quarter.counted && quarter.left.known)
                {
                    freshMin = fresh.left.seconds / QuestValue::SECONDS_PER_MINUTE;
                    quarterMin = quarter.left.seconds / QuestValue::SECONDS_PER_MINUTE;
                    freshValue = fresh.value;
                    quarterValue = quarter.value;
                    freshMinutes.push_back(freshMin);
                    quarterMinutes.push_back(quarterMin);
                    for (std::size_t r = 0; r < VALUE_RATE_COUNT; ++r)
                    {
                        freshValues[r].push_back(QuestValue::ValueOf(fresh.worth, fresh.left, VALUE_RATES[r] * rate));
                        quarterValues[r].push_back(
                            QuestValue::ValueOf(quarter.worth, quarter.left, VALUE_RATES[r] * rate));
                    }
                }
            }
            char line[256];
            std::snprintf(line, sizeof(line),
                          "%llu\t%u\t%s\t%u\t%s\t%.1f\t%.2f\t%.1f\t%.1f\t%.1f\t%u\t%.2f\t%.1f\t%.2f\t%.1f",
                          static_cast<unsigned long long>(bot.bot), static_cast<unsigned>(bot.level),
                          group ? "take" : "held", quest.id, status, reading.worth, minutes, at[0], at[1], at[2],
                          reading.left.node, freshMin, freshValue, quarterMin, quarterValue);
            valueLines.emplace_back(line);
        };

        std::vector<QuestFields::Need> const needs =
            QuestFields::Needs(world.index, bot.quests, bot.team, pricing, bot.groupSize);
        std::vector<std::uint32_t> inLog;
        for (QuestSlot const& slot : bot.quests)
            if (QuestRecord const* quest = slot.quest ? world.index.Find(slot.quest) : nullptr)
            {
                inLog.push_back(quest->id);
                note(0, *quest, QuestValue::ReadingOf(*quest, needs, where, bot.position, pricing, rate));
            }
        std::sort(inLog.begin(), inLog.end());
        Take::Facts const facts{.race = bot.race,
                                .level = bot.level,
                                .eliteGroup = false,
                                .rewarded = bot.rewardedQuests,
                                .inLog = inLog,
                                .givenUp = {},
                                .takeable = bot.takeable};
        std::vector<std::uint32_t> const candidates = QuestFields::TakeCandidates(
            world.index, bot.position.map, bot.position.x, bot.position.y, GoalRoute::WHOLE_MAP_YARDS);
        std::vector<std::uint32_t> takes;
        for (QuestFields::Need const& take :
             QuestFields::TakeNeeds(world.index, facts, bot.position.map, candidates, pricing))
            takes.push_back(take.quest);
        std::sort(takes.begin(), takes.end());
        takes.erase(std::unique(takes.begin(), takes.end()), takes.end());
        for (std::uint32_t const id : takes)
            if (QuestRecord const* quest = world.index.Find(id))
                note(1, *quest, ReadSlot(FreshSlot(*quest), *quest, bot, pricing, where, rate));

        // The rough walk beside the search's seconds, from the state's place, on its map
        TravelRoute::NodeCosts const costs = NodeSearch(graph, bot.route, RouteCostInputs{})(
            bot.position, NodeRoute::BOUND_MINUTES * QuestValue::SECONDS_PER_MINUTE);
        auto const roughOf = [&bot, &where](TravelGraphNode const& node)
        {
            return std::hypot(node.x - bot.position.x, node.y - bot.position.y, node.z - bot.position.z) /
                   std::max(where.runSpeed, 1.0f);
        };
        for (std::uint32_t at = 0; at < costs.seconds.size(); ++at)
        {
            float const seconds = costs.seconds[at];
            TravelGraphNode const& node = graph.GetNode(at);
            if (seconds < TravelRoute::UNREACHED && seconds >= AT_HAND_SECONDS && node.mapId == bot.position.map)
                walkRatios.push_back(roughOf(node) / seconds);
        }
        std::sort(picked.begin(), picked.end());
        picked.erase(std::unique(picked.begin(), picked.end()), picked.end());
        for (std::uint32_t const id : picked)
        {
            std::uint32_t const at = graph.IndexOfId(id);
            float const seconds = at < costs.seconds.size() ? costs.seconds[at] : TravelRoute::UNREACHED;
            if (seconds >= TravelRoute::UNREACHED)
                ++pickedUnpriced;
            else if (seconds < AT_HAND_SECONDS)
                ++pickedAtHand;
            else
                pickedRatios.push_back(roughOf(graph.GetNode(at)) / seconds);
        }
    }

    void PrintValues() const
    {
        std::printf(
            "values (questing-4 QU15, QuestValue.h): the worth less the going rate (QU30's yellow quests per hour by "
            "level band, each a quest of the bot's level's XP) times the time left, never below 0, at %.1f, %.1f and "
            "%.1f times the rate. A time left summed quest by quest counts shared walks twice, so it may read too "
            "long; the rough walk (straight distance at run speed) may be far from the searches' seconds\n",
            VALUE_RATES[0], VALUE_RATES[1], VALUE_RATES[2]);
        std::vector<float> worths;
        for (std::size_t g = 0; g < valueGroups.size(); ++g)
        {
            ValueGroup const& group = valueGroups[g];
            worths.insert(worths.end(), group.worths.begin(), group.worths.end());
            std::size_t const valued = group.worths.size();
            std::printf(
                "values %s: %zu listed, %zu without a need, %zu unknown (work or ender on another map), %zu "
                "of worth 0, %zu valued: worth median %.0f p90 %.0f, minutes left median %.1f p10 %.1f p90 "
                "%.1f\n",
                g ? "takeable" : "held", group.listed, group.skipped, group.unknown, group.worthless, valued,
                QuantileOf(group.worths, 0.5f), QuantileOf(group.worths, 0.9f), QuantileOf(group.minutes, 0.5f),
                QuantileOf(group.minutes, 0.1f), QuantileOf(group.minutes, 0.9f));
            for (std::size_t r = 0; r < VALUE_RATE_COUNT; ++r)
                std::printf(
                    "  at %.1fx the rate: %s of the valued at 0 (%zu of %zu; %s with those of worth 0), value "
                    "median %.0f p10 %.0f p90 %.0f\n",
                    VALUE_RATES[r], ShareOf(group.atZero[r], valued).c_str(), group.atZero[r], valued,
                    ShareOf(group.atZero[r] + group.worthless, valued + group.worthless).c_str(),
                    QuantileOf(group.values[r], 0.5f), QuantileOf(group.values[r], 0.1f),
                    QuantileOf(group.values[r], 0.9f));
        }
        std::printf(
            "values fresh and three quarters done (%zu held and takeable quests with a worth, median %.0f): "
            "minutes left median %.1f and %.1f\n",
            freshMinutes.size(), QuantileOf(worths, 0.5f), QuantileOf(freshMinutes, 0.5f),
            QuantileOf(quarterMinutes, 0.5f));
        for (std::size_t r = 0; r < VALUE_RATE_COUNT; ++r)
            std::printf("  at %.1fx the rate: value median fresh %.0f, three quarters done %.0f\n", VALUE_RATES[r],
                        QuantileOf(freshValues[r], 0.5f), QuantileOf(quarterValues[r], 0.5f));
        std::printf(
            "values walk: %zu nodes priced on the bot's map within %.0f min: rough over searched median %.2f "
            "p10 %.2f p90 %.2f, off by more than half %s; the nodes walked to first: %zu priced, median %.2f "
            "p10 %.2f p90 %.2f, off by more than half %s (%zu at hand, %zu beyond the bound or without a "
            "way)\n",
            walkRatios.size(), NodeRoute::BOUND_MINUTES, QuantileOf(walkRatios, 0.5f), QuantileOf(walkRatios, 0.1f),
            QuantileOf(walkRatios, 0.9f), ShareOf(OffCount(walkRatios), walkRatios.size()).c_str(), pickedRatios.size(),
            QuantileOf(pickedRatios, 0.5f), QuantileOf(pickedRatios, 0.1f), QuantileOf(pickedRatios, 0.9f),
            ShareOf(OffCount(pickedRatios), pickedRatios.size()).c_str(), pickedAtHand, pickedUnpriced);
    }

    void Measure(State const& state)
    {
        Snapshot bot = state.bot;
        TakeFixture::Answer(bot, world.index);
        Totals& t = totals[state.size];
        ++t.states;
        t.heldMin = std::min(t.heldMin, bot.quests.size());
        t.heldMax = std::max(t.heldMax, bot.quests.size());
        t.heldSum += static_cast<double>(bot.quests.size());

        // The warm-up, without a meter: the plan every metered build must equal
        Goals::RoutePlan const plainPlan = Run(bot, {}, nullptr).plan;
        std::string const plain = Canon(plainPlan);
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
                           "\t" + farColumn);
        Round4(bot, plainPlan);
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
                "candidate's); route worth per minute median %.2f p90 %.2f; zone the nearest far zone %zu, "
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
        Check(plansChecked > 0 && plansDiffer == 0,
              "the plan is the same with and without a meter: " + std::to_string(plansDiffer) + " of " +
                  std::to_string(plansChecked) + " differ");
        Check(timersChecked > 0 && timersWrong == 0,
              "a timer gets each of the six parts (seven with --far) once per build: " + std::to_string(timersWrong) +
                  " wrong");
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
            Check(farNearChecked > 0 && farNearDiffer == 0,
                  "far: the near route with the far lane is the one without, stop by stop (" +
                      std::to_string(farNearDiffer) + " of " + std::to_string(farNearChecked) + " differ)");
            Check(farPlaceNear == 0,
                  "far: no far place lies within the bound on the bot's map (" + std::to_string(farPlaceNear) + " do)");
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
}  // namespace

int main(int argc, char** argv)
{
    if (argc < 4)
    {
        std::printf(
            "usage: quest-route-bench-selftest <repo> <dbc> <graph> [--fixture <file> --states <file>] "
            "[--repeats N] [--seed S] [--per-state <file>] [--far N] [--gates <dir>] [--values <file>]\n");
        return 2;
    }
    std::filesystem::path const root = argv[1];
    std::filesystem::path const dbcDir = argv[2];
    std::filesystem::path const graphDir = argv[3];
    std::filesystem::path fixturePath;
    std::filesystem::path statesPath;
    std::filesystem::path perStatePath;
    std::filesystem::path valuesPath;  // questing-4 QU15
    std::filesystem::path gatesDir;    // the portal links' gates (tests/PortalGateFiles.h); none: every portal open
    int repeats = 0;
    std::uint32_t seed = DEFAULT_SEED;
    Switches switches;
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
        else if (option == "--gates")
            gatesDir = argv[i + 1];
        else if (option == "--values")
            valuesPath = argv[i + 1];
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
    std::printf("%s; spawn respawn times scaled %zu; far places %zu\n", switches.names.empty() ? " none" : "",
                respawnsScaled, switches.depth.farPlaces);

    Bench bench{graph, world, repeats ? repeats : (real ? FIXTURE_REPEATS : GENERATED_REPEATS)};
    bench.switches = switches;
    for (State const& state : states)
        bench.Measure(state);
    if (!valuesPath.empty())
        for (State const& state : states)
            bench.Values(state);
    bench.Print();
    bench.PrintRound4();
    bench.PrintUnderWay();
    bench.PrintFar();
    if (!valuesPath.empty())
    {
        bench.PrintValues();
        std::ofstream out(valuesPath, std::ios::binary);
        out << "bot\tlevel\tgroup\tquest\tstatus\tworth\tminutes\tvalue_half\tvalue_one\tvalue_two\tnode\tfresh_"
               "minutes\tfresh_value\tquarter_minutes\tquarter_value\n";
        for (std::string const& line : bench.valueLines)
            out << line << '\n';
        Check(static_cast<bool>(out), "the value lines are written to " + valuesPath.string());
    }
    bench.Checks();
    if (!perStatePath.empty())
    {
        std::ofstream out(perStatePath, std::ios::binary);
        out << "bot\tlevel\theld\tsize\tus_mean\tus_worst\tstops\tworth\tminutes\troute_per_min\tfirst_per_min\tfirst_"
               "node\torders\tat_hand\tcompared\ttie\tunder_way\tuw_share\t"
               "key_first\tkey_per_min\tkey_tie\tkey_verdict\tfar\n";
        for (std::string const& line : bench.perState)
            out << line << '\n';
        Check(static_cast<bool>(out), "the per-state lines are written to " + perStatePath.string());
    }
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
