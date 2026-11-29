/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The planner's cost bench (questing-2 QS21, QS24d; decision QS.17): the node route's GoalRoute::Build over bot
// states, timed part by part (NodeRoute::Meter and the needs' timer) with the loop counts that explain the time,
// printed per log size (about 10, 40 and 100 held quests), and what the route's depth buys: per state the route of
// 1, 2, 3 and 5 stops at a bound and horizon of 10, 20 and 30 minutes against 5 stops and 30 minutes, how often the
// first stop differs and the worth per minute between them, then the bound and the horizon each cut alone (the bound
// decides a search's cost, the horizon a route's end). The quest index and the node targets are built from a
// fixture as the workers build them (QuestIndex::Build, QuestExec::MarkRefusals, ClassQuests::JoinInto;
// NodeTargets::Build, refused as the server refuses a dataset of another graph); each step's search is a NodeSearch
// over the given travel graph, as the planner job's.
//   quest-route-bench-selftest <repo> <dbc> <graph> [--fixture <file> --states <file>] [--repeats N] [--seed S]
// <graph> is a folder of graph update files (TravelGraphSql::Load). Without --fixture and --states: a generated gather,
// node rows over the given graph's nodes and generated logs (the manifest's run). The checks: the fixture's serializer
// lists every member of its structs and reads back what it wrote; the plan is the same with and without a meter; a
// timer gets each part once per build; the leaf parts (needs, search, list, offers, choose) sum to the route's time
// (this bench's own clock around the call) within a tenth; neither the stop count nor the horizon changes the first
// stop. --fixture is
// `playerbots planner benchfixture`'s file; --states a TSV:
//   bot level race class map x y z quests rewarded
// quests: id:status:c1:c2:c3:c4 joined by ',' (status as character_queststatus: 1 complete, 3 incomplete, 5 failed;
// c1-c4 its mobcount1-4); rewarded: ids joined by ','; '-' for none. Lines starting with '#' and the header are skipped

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
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "ClassQuestJoin.h"
#include "GoalRoute.h"
#include "PlannerRouteCost.h"
#include "QuestBenchFixture.h"
#include "QuestExecRules.h"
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
// The depth's table: one value for the bound and the horizon (the bound is the route's horizon) times the stops, each
// against the last of both
constexpr float DEPTH_MINUTES[] = {10.0f, 20.0f, 30.0f};
constexpr std::size_t DEPTH_STOPS[] = {1, 2, 3, 5};
constexpr std::size_t DEPTH_MINUTE_COUNT = std::size(DEPTH_MINUTES);
constexpr std::size_t DEPTH_STOP_COUNT = std::size(DEPTH_STOPS);
constexpr std::size_t DEPTH_CELLS = DEPTH_MINUTE_COUNT * DEPTH_STOP_COUNT;
// The bound and the horizon apart, at the table's most stops: per smaller value of the table the bound cut to it with
// the horizon at the last, then the horizon cut with the bound at the last
constexpr std::size_t DEPTH_APART = 2 * (DEPTH_MINUTE_COUNT - 1);
constexpr std::size_t STOP_COUNTS = 6;         // routes of 0 to 5 stops, the last also more
constexpr float NODE_REACH_YARDS = 100.0f;     // the generated node rows: every node this near holds a target
constexpr float NODE_FALLBACK_YARDS = 200.0f;  // else the nearest this near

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
    build.graphTag = "generated";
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
    auto const field =
        [&fixture](FieldKind kind, std::uint32_t entry, float x, float y, std::uint8_t level, bool hostile)
    {
        FieldSpawn spawn;
        spawn.kind = kind;
        spawn.entry = entry;
        spawn.mapId = MAP;
        spawn.x = x;
        spawn.y = y;
        spawn.z = GROUND_Z;
        spawn.minLevel = kind == FieldKind::Object ? 0 : level;
        spawn.maxLevel = kind == FieldKind::Object ? 0 : static_cast<std::uint8_t>(level + 1);
        spawn.hostile = hostile;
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
        field(FieldKind::Creature, place.entry, place.x, place.y, 30, false);
    }
    for (std::uint32_t at = 0; at < CREATURES + OBJECTS; ++at)
    {
        bool const object = at >= CREATURES;
        std::uint32_t const entry = object ? FIRST_OBJECT + at - CREATURES : FIRST_CREATURE + at;
        std::uint8_t const level = static_cast<std::uint8_t>(gen.Int(1, 20));
        float cx = 0.0f;
        float cy = 0.0f;
        point(cx, cy);
        for (int s = gen.Int(3, 8); s > 0; --s)
        {
            float const x = cx + gen.Real(-60.0f, 60.0f);
            float const y = cy + gen.Real(-60.0f, 60.0f);
            gather.targets.push_back({entry, object, MAP, x, y, GROUND_Z});
            field(object ? FieldKind::Object : FieldKind::Creature, entry, x, y, level, !object);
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
                slot.state = gen.Chance(0.25f) ? Circuit::SLOT_COMPLETE : 0;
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
        if (cols.size() != 10)
        {
            error = "line " + std::to_string(number) + ": " + std::to_string(cols.size()) + " columns, not 10";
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
                slot.state = status == QUEST_STATUS_COMPLETE ? Circuit::SLOT_COMPLETE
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
        std::size_t const held = bot.quests.size();
        states.push_back({std::move(bot), SizeOf(held)});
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
            << order.allowanceYards << ' ' << order.walkMinutes << ' ' << order.minutes << ' ' << order.worthPerMinute
            << ' ' << order.leaveBelow;
        for (QuestOrderNeed const& need : order.expected)
            out << " (" << need.quest << ' ' << need.objective << ' ' << need.credits << ')';
        out << '\n';
    }
    out << plan.worth << ' ' << plan.minutes << ' ' << plan.walkCalls << ' ' << plan.gaps << ' ' << plan.noWay << ' '
        << plan.deadlyFields;
    for (QuestOrderNeed const& need : plan.unreached)
        out << " u(" << need.quest << ' ' << need.objective << ' ' << need.credits << ')';
    return out.str();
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

// One depth over the states: against the last minutes and stops of the table, per state
struct DepthCell
{
    std::size_t states{0};
    std::size_t firstDiffers{0};
    double firstRate{0.0}, firstRateReference{0.0}, routeRate{0.0}, routeRateReference{0.0};
    double nanos{0.0}, searches{0.0}, stops{0.0};
};

struct Totals
{
    std::size_t states{0};
    std::size_t heldMin{SIZE_MAX};
    std::size_t heldMax{0};
    double heldSum{0.0};
    std::vector<double> routeMicros;  // one per build
    std::array<double, PART_COUNT> partNanos{};
    double outerNanos{0.0};
    double logSlots{0}, needs{0}, takes{0}, listed{0}, priced{0}, offers{0}, candidates{0}, searches{0}, stops{0},
        fieldStops{0}, shortStays{0}, deadlyAsks{0}, deadlyNodes{0}, awareness{0}, unreached{0}, noWay{0};
    std::array<std::size_t, STOP_COUNTS> stopCounts{};
    std::array<DepthCell, DEPTH_CELLS> depth{};
    std::array<DepthCell, DEPTH_APART> apart{};
};

struct Timed
{
    Goals::RoutePlan plan;
    double outerNanos{0.0};
    std::uint32_t asks{0};
};

// One build of a depth into its cell, against the reference build of the same state
void AddDepth(DepthCell& cell, Timed const& run, std::uint32_t searches, Goals::RoutePlan const& reference)
{
    ++cell.states;
    cell.firstDiffers += FirstOf(run.plan) == FirstOf(reference) ? 0 : 1;
    cell.firstRate += FirstRate(run.plan);
    cell.firstRateReference += FirstRate(reference);
    cell.routeRate += RouteRate(run.plan);
    cell.routeRateReference += RouteRate(reference);
    cell.nanos += run.outerNanos;
    cell.searches += searches;
    cell.stops += static_cast<double>(run.plan.orders.size());
}

void PrintCell(char const* depth, DepthCell const& c)
{
    if (!c.states)
        return;
    double const states = static_cast<double>(c.states);
    std::printf(
        "    %s: first stop differs in %zu of %zu (%.1f %%); first stop %.2f/min (%+.2f), route %.2f/min "
        "(%+.2f); %.1f us per route, searches %.2f, stops %.2f\n",
        depth, c.firstDiffers, c.states, 100.0 * c.firstDiffers / states, c.firstRate / states,
        (c.firstRate - c.firstRateReference) / states, c.routeRate / states,
        (c.routeRate - c.routeRateReference) / states, c.nanos / 1000.0 / states, c.searches / states,
        c.stops / states);
}

void PrintDepth(std::array<DepthCell, DEPTH_CELLS> const& cells, std::array<DepthCell, DEPTH_APART> const& apart)
{
    std::size_t const most = DEPTH_STOPS[DEPTH_STOP_COUNT - 1];
    float const last = DEPTH_MINUTES[DEPTH_MINUTE_COUNT - 1];
    char depth[64];
    std::printf("  depth against %zu stops at %.0f min (bound and horizon), per state:\n", most, last);
    for (std::size_t m = 0; m < DEPTH_MINUTE_COUNT; ++m)
        for (std::size_t n = 0; n < DEPTH_STOP_COUNT; ++n)
        {
            std::snprintf(depth, sizeof(depth), "%zu stops, %2.0f min", DEPTH_STOPS[n], DEPTH_MINUTES[m]);
            PrintCell(depth, cells[m * DEPTH_STOP_COUNT + n]);
        }
    std::printf("  the bound and the horizon apart, %zu stops, against the same:\n", most);
    for (std::size_t m = 0; m + 1 < DEPTH_MINUTE_COUNT; ++m)
    {
        std::snprintf(depth, sizeof(depth), "bound %2.0f min, horizon %.0f", DEPTH_MINUTES[m], last);
        PrintCell(depth, apart[2 * m]);
        std::snprintf(depth, sizeof(depth), "horizon %2.0f min, bound %.0f", DEPTH_MINUTES[m], last);
        PrintCell(depth, apart[2 * m + 1]);
    }
}

struct Bench
{
    TravelGraph const& graph;
    World const& world;
    int repeats{1};
    std::array<Totals, SIZE_COUNT> totals{};
    std::array<DepthCell, DEPTH_CELLS> allDepth{};
    std::array<DepthCell, DEPTH_APART> allApart{};
    std::size_t plansChecked{0};
    std::size_t plansDiffer{0};
    std::size_t timersChecked{0};
    std::size_t timersWrong{0};
    std::size_t routesWithStops{0};
    std::size_t routesWithFieldStops{0};
    std::size_t depthChecked{0};
    std::size_t depthBroken{0};

    // A build with each step's search a NodeSearch over the bot's route snapshot (a job's) and awareness stubbed,
    // timed from outside
    Timed Run(Snapshot const& bot, GoalRoute::PartTimer const& timer, Meter* meter,
              GoalRoute::Depth const& depth = {}) const
    {
        NodeRoute::Search const search = NodeSearch(graph, bot.route, RouteCostInputs{});
        Goals::Situation situation;
        situation.onCircuit = false;
        Goals::Model const model = Goals::Prepare(bot, situation);
        std::uint32_t awarenessAsks = 0;
        CircuitContext context;
        context.quests = &world.index;
        context.weights = Goals::CircuitWeightsFor(model);
        context.deadly = [&awarenessAsks](Place const&, std::uint8_t, std::uint8_t)
        {
            ++awarenessAsks;
            return false;
        };
        Timed timed;
        auto const started = std::chrono::steady_clock::now();
        timed.plan = GoalRoute::Build(graph, world.nodes, search, bot, context, situation, timer, meter, depth);
        auto const ended = std::chrono::steady_clock::now();
        timed.outerNanos =
            static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(ended - started).count());
        timed.asks = awarenessAsks;
        return timed;
    }

    // The depth's table for one state, then the bound and the horizon each cut alone; by construction only the bound
    // can change the first stop (NodeRoute::Build takes the first search's best), which is checked
    void Depth(Snapshot const& bot, Totals& t)
    {
        std::vector<Timed> runs;
        std::vector<std::uint32_t> searches;
        for (float const minutes : DEPTH_MINUTES)
            for (std::size_t const stops : DEPTH_STOPS)
            {
                Meter meter;
                runs.push_back(Run(bot, {}, &meter, GoalRoute::Depth{stops, minutes, minutes}));
                searches.push_back(meter.searches);
            }
        Goals::RoutePlan const& reference = runs.back().plan;
        for (std::size_t m = 0; m < DEPTH_MINUTE_COUNT; ++m)
            for (std::size_t n = 0; n + 1 < DEPTH_STOP_COUNT; ++n)
            {
                ++depthChecked;
                depthBroken += FirstOf(runs[m * DEPTH_STOP_COUNT + n].plan) ==
                                       FirstOf(runs[m * DEPTH_STOP_COUNT + DEPTH_STOP_COUNT - 1].plan)
                                   ? 0
                                   : 1;
            }
        for (std::size_t c = 0; c < DEPTH_CELLS; ++c)
            for (DepthCell* cell : {&t.depth[c], &allDepth[c]})
                AddDepth(*cell, runs[c], searches[c], reference);
        std::size_t const most = DEPTH_STOPS[DEPTH_STOP_COUNT - 1];
        float const last = DEPTH_MINUTES[DEPTH_MINUTE_COUNT - 1];
        for (std::size_t a = 0; a < DEPTH_APART; ++a)
        {
            float const minutes = DEPTH_MINUTES[a / 2];
            bool const boundCut = a % 2 == 0;
            Meter meter;
            Timed const run =
                Run(bot, {}, &meter, GoalRoute::Depth{most, boundCut ? last : minutes, boundCut ? minutes : last});
            if (!boundCut)
            {
                ++depthChecked;
                depthBroken += FirstOf(run.plan) == FirstOf(reference) ? 0 : 1;
            }
            for (DepthCell* cell : {&t.apart[a], &allApart[a]})
                AddDepth(*cell, run, meter.searches, reference);
        }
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
        std::string const plain = Canon(Run(bot, {}, nullptr).plan);
        std::vector<std::string> names;
        GoalRoute::PartTimer const named = [&names](char const* part, std::uint64_t) { names.emplace_back(part); };
        ++plansChecked;
        plansDiffer += Canon(Run(bot, named, nullptr).plan) == plain ? 0 : 1;
        std::vector<std::string> const expected = {GoalRoute::PART_NEEDS,  GoalRoute::PART_STOPS,
                                                   GoalRoute::PART_SEARCH, GoalRoute::PART_LIST,
                                                   GoalRoute::PART_OFFERS, GoalRoute::PART_CHOOSE};
        ++timersChecked;
        timersWrong += names == expected ? 0 : 1;
        std::uint64_t needsMicros = 0;
        GoalRoute::PartTimer const needsTimer = [&needsMicros](char const* part, std::uint64_t micros)
        {
            if (std::strcmp(part, GoalRoute::PART_NEEDS) == 0)
                needsMicros = micros;
        };
        for (int r = 0; r < repeats; ++r)
        {
            Meter meter;
            needsMicros = 0;
            Timed const timed = Run(bot, needsTimer, &meter);
            Goals::RoutePlan const& plan = timed.plan;
            ++plansChecked;
            plansDiffer += Canon(plan) == plain ? 0 : 1;
            t.routeMicros.push_back(timed.outerNanos / 1000.0);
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
            t.stops += static_cast<double>(plan.orders.size());
            t.fieldStops += meter.fieldStops;
            t.shortStays += meter.shortStays;
            t.deadlyAsks += meter.deadlyAsks;
            t.deadlyNodes += meter.deadlyNodes;
            t.awareness += timed.asks;
            t.unreached += plan.gaps;
            t.noWay += plan.noWay ? 1 : 0;
            ++t.stopCounts[std::min(plan.orders.size(), STOP_COUNTS - 1)];
            routesWithStops += plan.orders.empty() ? 0 : 1;
            routesWithFieldStops += meter.fieldStops ? 1 : 0;
        }
        Depth(bot, t);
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
                "candidates %.1f, searches %.2f (%.1f us a search), stops %.2f\n",
                t.logSlots / builds, t.needs / builds, t.takes / builds, t.listed / builds, t.priced / builds,
                t.offers / builds, t.candidates / builds, t.searches / builds,
                t.searches ? t.partNanos[1] / 1000.0 / t.searches : 0.0, t.stops / builds);
            std::printf(
                "  per route: deadly asks %.1f, deadly nodes %.2f, awareness asks %.1f, unreached %.2f, no way %.2f; "
                "field stops %.2f, of them ending before the stay %.1f %%\n",
                t.deadlyAsks / builds, t.deadlyNodes / builds, t.awareness / builds, t.unreached / builds,
                t.noWay / builds, t.fieldStops / builds, t.fieldStops ? 100.0 * t.shortStays / t.fieldStops : 0.0);
            std::printf("  routes by stops:");
            for (std::size_t n = 0; n < STOP_COUNTS; ++n)
                std::printf(" %zu%s %zu", n, n + 1 == STOP_COUNTS ? "+:" : ":", t.stopCounts[n]);
            std::printf("\n");
            PrintDepth(t.depth, t.apart);
        }
        std::printf("all sizes:\n");
        PrintDepth(allDepth, allApart);
    }

    void Checks() const
    {
        Check(plansChecked > 0 && plansDiffer == 0,
              "the plan is the same with and without a meter: " + std::to_string(plansDiffer) + " of " +
                  std::to_string(plansChecked) + " differ");
        Check(timersChecked > 0 && timersWrong == 0,
              "a timer gets each of the six parts once per build: " + std::to_string(timersWrong) + " wrong");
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
        Check(routesWithStops > 0, "some route has a stop");
        Check(routesWithFieldStops > 0, "some route has a field stop");
        Check(depthChecked > 0 && depthBroken == 0,
              "at each bound neither the stop count nor the horizon changes the first stop: " +
                  std::to_string(depthBroken) + " of " + std::to_string(depthChecked) + " differ");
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
            "[--repeats N] [--seed S]\n");
        return 2;
    }
    std::filesystem::path const root = argv[1];
    std::filesystem::path const dbcDir = argv[2];
    std::filesystem::path const graphDir = argv[3];
    std::filesystem::path fixturePath;
    std::filesystem::path statesPath;
    int repeats = 0;
    std::uint32_t seed = DEFAULT_SEED;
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
    if (!TravelGraphSql::Load(root, dbcDir, graph, info, error, graphDir))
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
    NodeTargetBuildRow const nodeBuild = fixture.nodeBuild;
    auto const buildStart = std::chrono::steady_clock::now();
    World const world = Built(std::move(fixture));
    long long const buildMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - buildStart).count();
    std::string const refusal = world.nodes.Refusal(
        graph.NodeCount(), [&graph](std::uint32_t id) { return graph.IndexOfId(id) != TravelGraph::NO_NODE; });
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
    std::printf(
        "assumptions: awareness's ground a stub that answers no (it counts the asks; the server asks "
        "Awareness::GroundAt once per node with an offer, so its offers cost more); takeable modelled by "
        "TakeFixture; weights from the default model; no unlock bonus, no upgrades, nothing given up or closed; "
        "route params default, no stuck edges, no flight maps; the bot's route state with no money, no known taxi "
        "node, no hearthstone, unmounted at 7 yd/s, no flying, transports allowed; the graph as its files hold it "
        "(the server leaves out the portal links the core cannot carry a bot over); each step's search a NodeSearch "
        "(TravelRoute::CostsFrom) as the planner job's; the parts are laps of one clock and the needs' timer, the "
        "route time this bench's clock around GoalRoute::Build; the depth's builds run once per state\n");

    Bench bench{graph, world, repeats ? repeats : (real ? FIXTURE_REPEATS : GENERATED_REPEATS)};
    for (State const& state : states)
        bench.Measure(state);
    bench.Print();
    bench.Checks();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
