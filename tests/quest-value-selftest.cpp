/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of a held quest's value (questing-4 QU15, decision QU.15; QuestValue.h): its worth less the going rate
// times its time left, never below 0, the time left the straight walk to the nearest node of its open work, its
// credits left at their seconds and the straight walk on to its ender. On a planted graph and node targets: of two
// states of one quest the one with fewer credits left is worth more; the value never passes the worth and never falls
// below 0; a place farther from the work gives less; a ready quest at its ender is worth its whole worth; kills and
// items of one quest add their times; work without a node walks straight to the ender; work or enders only on another
// map leave the time unknown and the value 0; the log's value is the sum of its quests'.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Bot /I src/Mgr/Travel /I src/Ai/Awareness
//     tests/quest-value-selftest.cpp

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "NodeTargets.h"
#include "QuestFields.h"
#include "QuestValue.h"
#include "TravelGraph.h"

using namespace Planner;
using namespace Planner::QuestFields;

namespace
{
constexpr std::uint32_t MAP_A = 0;
constexpr std::uint32_t MAP_B = 1;
constexpr std::uint8_t TEAM = 0;
constexpr std::uint8_t LEVEL = 10;
constexpr float RUN_SPEED = 7.0f;  // yards per second
constexpr std::uint32_t XP_BASE = 600;
constexpr std::uint32_t WOLF = 700;       // spawned at the wolf node
constexpr std::uint32_t BOAR = 701;       // spawned only on map B
constexpr std::uint32_t UNSPAWNED = 702;  // no node holds it
constexpr std::uint32_t PELT = 710;       // an item nothing gives
constexpr std::uint32_t CLERK = 720;      // the ender on map A, at the origin
constexpr std::uint32_t FAR_CLERK = 721;  // the ender on map B
constexpr std::uint32_t WOLF_NODE = 2;
constexpr float WOLF_X = 700.0f;
constexpr std::uint32_t WOLVES = 10;  // kill 8 wolves
constexpr std::uint32_t MIXED = 11;   // kill 3 wolves, bring 2 pelts
constexpr std::uint32_t WOLVES3 = 12;
constexpr std::uint32_t NO_NODE = 13;  // kill 4 of a creature no node holds
constexpr std::uint32_t BOARS = 14;    // its work only on map B
constexpr std::uint32_t FAR_END = 15;  // its ender only on map B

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

bool Near(float a, double b) { return std::fabs(static_cast<double>(a) - b) <= 1e-3 * std::max(1.0, std::fabs(b)); }

struct World
{
    TravelGraph graph;
    std::optional<NodeTargets> targets;
    QuestIndex index;
    Pricing pricing;
};

QuestObjective ObjectiveOf(ObjectiveKind kind, std::uint32_t target, std::uint32_t count, std::int32_t poi)
{
    QuestObjective objective;
    objective.kind = kind;
    objective.target = target;
    objective.count = count;
    objective.poiIndex = poi;
    return objective;
}

QuestRecord QuestOf(std::uint32_t id, std::vector<QuestObjective> objectives, std::uint32_t ender = 0)
{
    QuestRecord quest;
    quest.id = id;
    quest.level = LEVEL;
    quest.minLevel = LEVEL;
    quest.xpBase = XP_BASE;
    quest.objectives = std::move(objectives);
    quest.enders = {ender};
    return quest;
}

QuestPlace PlaceOf(std::uint32_t entry, std::uint32_t map, float x)
{
    QuestPlace place;
    place.mapId = map;
    place.x = x;
    place.entry = entry;
    return place;
}

// Node 1 at the origin, the wolf node WOLF_X east of it (map A), node 3 on map B holding boars
void Plant(World& world)
{
    TravelGraphBuilder builder;
    builder.AddNode(1, "n1", MAP_A, 0.0f, 0.0f, 0.0f);
    builder.AddNode(WOLF_NODE, "n2", MAP_A, WOLF_X, 0.0f, 0.0f);
    builder.AddNode(3, "n3", MAP_B, 0.0f, 0.0f, 0.0f);
    for (auto const& [from, to] : {std::pair<std::uint32_t, std::uint32_t>{1, WOLF_NODE}, {WOLF_NODE, 1}})
    {
        TravelGraphBuilder::LinkRow row;
        row.fromId = from;
        row.toId = to;
        row.type = 1;
        row.distance = WOLF_X;
        builder.AddLink(row);
    }
    std::string error;
    builder.EndLinks(error);
    builder.AddPoint(1, WOLF_NODE, 0, MAP_A, 0.0f, 0.0f, 0.0f);
    builder.Finish(world.graph, error);
    world.graph.Publish(0, 0);
    Check(error.empty(), "the graph plants: " + error);

    std::vector<FieldSpawn> spawns;
    std::vector<NodeTargetRow> rows;
    for (auto const& [node, entry] : {std::pair<std::uint32_t, std::uint32_t>{WOLF_NODE, WOLF}, {3, BOAR}})
    {
        FieldSpawn spawn;
        spawn.kind = FieldKind::Creature;
        spawn.entry = entry;
        spawn.respawnSecs = 300;
        spawn.share = 1.0f;
        spawn.guid = static_cast<std::uint32_t>(spawns.size()) + 1;
        spawns.push_back(spawn);
        NodeTargetRow row;
        row.node = node;
        row.kind = static_cast<std::uint8_t>(FieldKind::Creature);
        row.key = spawn.guid;
        row.walkedYards = 30;
        rows.push_back(row);
    }
    NodeTargetBuildRow build;
    build.build = "test";
    build.graphNodes = 3;
    world.targets.emplace(NodeTargets::Build(build, rows, spawns));

    world.index.sources = SourceTable::Build(SourceGather{});
    QuestObjective const wolves = ObjectiveOf(ObjectiveKind::Kill, WOLF, 8, 0);
    QuestObjective const wolves3 = ObjectiveOf(ObjectiveKind::Kill, WOLF, 3, 0);
    world.index.quests = {QuestOf(WOLVES, {wolves}),
                          QuestOf(MIXED, {wolves3, ObjectiveOf(ObjectiveKind::Item, PELT, 2, POI_FIRST_ITEM)}),
                          QuestOf(WOLVES3, {wolves3}),
                          QuestOf(NO_NODE, {ObjectiveOf(ObjectiveKind::Kill, UNSPAWNED, 4, 0)}),
                          QuestOf(BOARS, {ObjectiveOf(ObjectiveKind::Kill, BOAR, 4, 0)}),
                          QuestOf(FAR_END, {ObjectiveOf(ObjectiveKind::Kill, WOLF, 2, 0)}, 1)};
    world.index.places = {PlaceOf(CLERK, MAP_A, 0.0f), PlaceOf(FAR_CLERK, MAP_B, 0.0f)};
    world.pricing.level = LEVEL;
}

QuestSlot SlotOf(std::uint32_t quest, std::uint16_t killed = 0, std::uint16_t held = 0, bool ready = false)
{
    QuestSlot slot;
    slot.quest = quest;
    slot.counters[0] = killed;
    slot.items[0] = held;
    slot.state = ready ? QuestPlan::SLOT_COMPLETE : 0;
    return slot;
}

QuestValue::Context ContextOf(World const& world)
{
    return {world.index, *world.targets, world.graph, TEAM, RUN_SPEED};
}

Place At(float x, std::uint32_t map = MAP_A) { return {map, x, 0.0f, 0.0f}; }

QuestValue::Reading Read(World const& world, QuestSlot const& slot, Place const& from, float rate)
{
    std::array<QuestSlot, 1> const log = {slot};
    std::vector<Need> const needs = Needs(world.index, log, TEAM, world.pricing, 1);
    return QuestValue::ReadingOf(*world.index.Find(slot.quest), needs, ContextOf(world), from, world.pricing, rate);
}

// The kinds' seconds per credit as Needs prices them
float KillSeconds() { return QuestPlan::ObjectiveSeconds(ObjectiveKind::Kill); }
float ItemSeconds() { return QuestPlan::ObjectiveSeconds(ObjectiveKind::Item); }

void Properties(World const& world)
{
    Place const near = At(100.0f);
    QuestValue::Reading const fresh = Read(world, SlotOf(WOLVES, 2), near, 0.0f);
    float const worth = fresh.worth;
    Check(fresh.counted && worth > 0.0f, "a planted quest is counted and worth something");
    // A rate at which the quest with 6 kills left keeps half its worth
    float const rate = worth / 2.0f / (fresh.left.seconds / QuestValue::SECONDS_PER_MINUTE);
    std::printf("quest-value: worth %.1f, %.1f s left at 6 kills, rate %.3f per minute (going rate %.3f)\n", worth,
                fresh.left.seconds, rate, QuestValue::RateOf(world.pricing));

    // The time left: the walk to the wolf node and on to the ender, and the kills left
    Check(fresh.left.known && fresh.left.node == WOLF_NODE, "the time is known, walked to the wolf node");
    Check(Near(fresh.left.seconds, (WOLF_X - 100.0f + WOLF_X) / RUN_SPEED + 6 * KillSeconds()),
          "time left = walk to the work + kills left + walk to the ender");

    // Of two states of one quest the one with fewer credits left is worth more
    QuestValue::Reading const behind = Read(world, SlotOf(WOLVES, 2), near, rate);
    QuestValue::Reading const ahead = Read(world, SlotOf(WOLVES, 6), near, rate);
    Check(ahead.left.seconds < behind.left.seconds, "fewer kills left, less time left");
    Check(ahead.value > behind.value, "fewer kills left, worth more");

    // A place farther from the work gives less
    QuestValue::Reading const far = Read(world, SlotOf(WOLVES, 2), At(-2000.0f), rate / 4.0f);
    QuestValue::Reading const close = Read(world, SlotOf(WOLVES, 2), near, rate / 4.0f);
    Check(far.value > 0.0f && far.value < close.value, "farther from the work, worth less");

    // A ready quest at its ender is worth its whole worth; elsewhere it walks to the ender only
    for (float const r : {0.0f, rate, 1e9f})
    {
        QuestValue::Reading const ready = Read(world, SlotOf(WOLVES, 8, 0, true), At(0.0f), r);
        Check(ready.counted && ready.left.known && ready.left.seconds == 0.0f && ready.value == ready.worth &&
                  ready.worth > 0.0f,
              "a ready quest at its ender is worth its whole worth at rate " + std::to_string(r));
    }
    QuestValue::Reading const walking = Read(world, SlotOf(WOLVES, 8, 0, true), At(350.0f), rate);
    Check(Near(walking.left.seconds, 350.0f / RUN_SPEED) && walking.left.node == 0,
          "a ready quest walks to its ender only");

    // Kills and items of one quest add their times
    QuestValue::Reading const mixed = Read(world, SlotOf(MIXED), near, rate);
    QuestValue::Reading const kills = Read(world, SlotOf(WOLVES3), near, rate);
    Check(Near(mixed.left.seconds - kills.left.seconds, 2 * ItemSeconds()), "two items add their seconds");
    Check(Near(kills.left.seconds, (2 * WOLF_X - 100.0f) / RUN_SPEED + 3 * KillSeconds()), "three kills add theirs");
    QuestValue::Reading const oneHeld = Read(world, SlotOf(MIXED, 0, 1), near, rate);
    Check(Near(mixed.left.seconds - oneHeld.left.seconds, ItemSeconds()), "an item held takes its seconds off");

    // Work without a node adds its credits and walks straight to the ender
    QuestValue::Reading const noNode = Read(world, SlotOf(NO_NODE), near, rate);
    Check(
        noNode.left.known && noNode.left.node == 0 && Near(noNode.left.seconds, 100.0f / RUN_SPEED + 4 * KillSeconds()),
        "work without a node: its credits and the walk to the ender");

    // Work or enders only on another map: unknown, worth 0
    for (std::uint32_t const id : {BOARS, FAR_END})
    {
        QuestValue::Reading const elsewhere = Read(world, SlotOf(id), near, 0.0f);
        Check(elsewhere.counted && !elsewhere.left.known && elsewhere.value == 0.0f,
              "quest " + std::to_string(id) + " on another map: unknown, worth 0");
    }

    // The value never passes the worth and never falls below 0
    std::uint32_t outside = 0;
    std::uint32_t checked = 0;
    for (std::uint16_t killed = 0; killed <= 8; ++killed)
        for (float x = -6000.0f; x <= 6000.0f; x += 1500.0f)
            for (float const r : {0.0f, rate / 10.0f, rate, rate * 10.0f, 1e9f})
                for (bool const ready : {false, true})
                {
                    QuestValue::Reading const reading = Read(world, SlotOf(WOLVES, killed, 0, ready), At(x), r);
                    ++checked;
                    bool const inside = reading.value >= 0.0f && reading.value <= reading.worth &&
                                        (r > 0.0f || reading.value == reading.worth);
                    outside += inside ? 0 : 1;
                }
    Check(outside == 0, "0 <= value <= worth, the worth at rate 0: " + std::to_string(outside) + " of " +
                            std::to_string(checked) + " outside");
}

void Rates(World const& world)
{
    Pricing pricing = world.pricing;
    float const expected = QuestValue::GOING_RATE[0] * Take::LevelXp(LEVEL) / QuestValue::MINUTES_PER_HOUR;
    Check(Near(QuestValue::RateOf(pricing), expected), "the going rate: the band's quests per hour at its XP");
    pricing.rough.rate = 2.0f;
    Check(Near(QuestValue::RateOf(pricing), 2.0 * expected), "the bench's factor scales it");
    pricing.rough.rate = 1.0f;
    pricing.level = 70;
    Check(
        Near(QuestValue::RateOf(pricing), QuestValue::GOING_RATE[4] * Take::LevelXp(70) / QuestValue::MINUTES_PER_HOUR),
        "level 70 takes the top band");
}

// The log's value is the sum of its quests' at the going rate; an empty slot and a quest the index lacks add nothing
void Logs(World const& world)
{
    Place const from = At(100.0f);
    QuestValue::Context const context = ContextOf(world);
    std::array<QuestSlot, 5> const log = {SlotOf(WOLVES, 3), SlotOf(MIXED, 8, 2, true), SlotOf(FAR_END), QuestSlot{},
                                          SlotOf(999)};
    std::vector<Need> const needs = Needs(world.index, log, TEAM, world.pricing, 1);
    float const rate = QuestValue::RateOf(world.pricing);
    float sum = 0.0f;
    for (QuestSlot const& slot : log)
        if (QuestRecord const* quest = slot.quest ? world.index.Find(slot.quest) : nullptr)
            sum += QuestValue::ReadingOf(*quest, needs, context, from, world.pricing, rate).value;
    float const value = QuestValue::LogValue(context, log, from, world.pricing, 1);
    Check(Near(value, sum) && value > 0.0f, "the log's value is its quests' sum");
    std::array<QuestSlot, 1> const ready = {SlotOf(MIXED, 8, 2, true)};
    Check(Near(QuestValue::LogValue(context, ready, At(0.0f), world.pricing, 1),
               QuestWorth(*world.index.Find(MIXED), world.pricing, world.index)),
          "a log of one ready quest at its ender: its worth");
}
}  // namespace

int main()
{
    World world;
    Plant(world);
    Properties(world);
    Rates(world);
    Logs(world);
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
