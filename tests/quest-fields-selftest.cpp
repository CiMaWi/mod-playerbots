/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the quest log's needs and takes (questing WQ14, QuestFields.h) and a kill's worth (questing-2
// QS24a, KillValues.h): generated logs (the seed is printed; argv[1] replays it) checked against the step's
// invariants, plus hand-built cases whose sums are worked by hand. Weights are the route's neutral ones
// (RouteWeights{}). What a node offers the needs is node-route-selftest.cpp's.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Bot /I src/Mgr/Travel /I src/Ai/Awareness
//     tests/quest-fields-selftest.cpp

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "ClassQuestJoin.h"
#include "FarTaste.h"
#include "KillValues.h"
#include "QuestFields.h"
#include "QuestOrderTypes.h"
#include "QuestTakeFixture.h"

using namespace Planner;
using namespace Planner::QuestFields;

namespace
{
constexpr std::uint32_t DEFAULT_SEED = 20261124;
constexpr std::size_t LOGS = 600;
constexpr std::uint32_t ALONE = 1;  // WQ38: the group size Needs is asked with: a lone bot, a party
constexpr std::uint32_t PARTY = 5;
constexpr std::uint32_t MAP_A = 0;
constexpr std::uint32_t MAP_B = 1;
constexpr std::int32_t CELL_LOW = -6;  // the made-up places span cells -6 to 5: a cell border and negative coordinates
constexpr std::int32_t CELL_HIGH = 5;
constexpr std::uint32_t FIRST_CREATURE = 100;
constexpr std::uint32_t CREATURES = 32;
constexpr std::uint32_t FIRST_UNSPAWNED = 900;  // creatures with no spawn: data gaps
constexpr std::uint32_t UNSPAWNED = 6;
constexpr std::uint32_t FIRST_OBJECT = 500;
constexpr std::uint32_t OBJECTS = 12;
constexpr std::uint32_t FIRST_ENDER = 700;  // friendly creatures: enders and talkers
constexpr std::uint32_t ENDERS = 8;
constexpr std::uint32_t FIRST_ITEM = 2000;
constexpr std::uint32_t ITEMS = 12;
constexpr std::uint32_t FIRST_QUEST = 10;
constexpr std::uint32_t USE_ITEM = 3000;
constexpr std::uint32_t EVENT_SPELL = 5000;
constexpr std::uint32_t UNKNOWN_QUEST = 99999;
constexpr std::uint8_t HUMAN = 1;  // a race of each side
constexpr std::uint8_t ORC = 2;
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

// One invariant over every generated log: the first violation names its log so it replays alone
struct Invariant
{
    explicit Invariant(char const* text) : name(text) {}

    char const* name;
    std::uint32_t checked{0};
    std::uint32_t broken{0};
    std::size_t firstLog{0};
    std::string firstWhat;

    void Note(bool ok, std::size_t log, std::string const& what)
    {
        ++checked;
        if (ok)
            return;
        if (!broken++)
        {
            firstLog = log;
            firstWhat = what;
        }
    }
};

struct Gen
{
    std::mt19937 random;

    int Int(int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); }
    float Real(float low, float high) { return std::uniform_real_distribution<float>(low, high)(random); }
    bool Chance(float p) { return Real(0.0f, 1.0f) < p; }
    std::uint32_t Pick(std::uint32_t first, std::uint32_t count)
    {
        return first + static_cast<std::uint32_t>(Int(0, static_cast<int>(count) - 1));
    }
};

struct World
{
    QuestIndex index;
    std::vector<QuestSlot> log;
    std::uint8_t team{0};
    std::uint32_t groupSize{ALONE};  // WQ38
    std::uint32_t mapId{MAP_A};      // the bot's map and level, for the takes
    std::uint8_t level{1};
};

struct Home
{
    std::uint32_t mapId{MAP_A};
    std::int32_t cellX{0};
    std::int32_t cellY{0};
};

// Cell-centred coordinates for hand-built cases
float Mid(std::int32_t cell) { return (static_cast<float>(cell) + 0.5f) * FIELD_CELL_YARDS; }

LootRow MakeLoot(std::uint32_t lootId, std::uint32_t item, float percent)
{
    LootRow row;
    row.lootId = lootId;
    row.item = item;
    row.chance = percent;
    return row;
}

void AddSource(SourceGather& gather, SourceKind kind, std::uint32_t owner, std::uint32_t item, float percent,
               bool spawned)
{
    gather.tables[static_cast<std::size_t>(kind)].push_back(MakeLoot(owner, item, percent));
    gather.owners.push_back({kind, owner, owner});
    if (spawned)
    {
        SourceSpawn spawn;
        spawn.entry = owner;
        spawn.isObject = kind == SourceKind::Object;
        gather.spawns.push_back(spawn);
    }
}

QuestObjective MakeObjective(ObjectiveKind kind, std::uint32_t target, std::uint32_t count, std::int32_t poi)
{
    QuestObjective objective;
    objective.kind = kind;
    objective.target = target;
    objective.count = count;
    objective.poiIndex = poi;
    return objective;
}

World Generate(Gen& gen)
{
    World w;
    w.team = static_cast<std::uint8_t>(gen.Int(0, 1));
    w.groupSize = gen.Chance(0.7f) ? ALONE : static_cast<std::uint32_t>(gen.Int(2, 5));
    w.level = static_cast<std::uint8_t>(gen.Int(1, 60));
    std::vector<Home> enderHomes(ENDERS);
    for (Home& h : enderHomes)
    {
        h.mapId = gen.Chance(0.8f) ? MAP_A : MAP_B;
        h.cellX = gen.Int(CELL_LOW, CELL_HIGH);
        h.cellY = gen.Int(CELL_LOW, CELL_HIGH);
    }

    // Item sources: corpses (some of creatures that never spawn), skins and chests, some below the chance floor
    SourceGather gather;
    std::set<std::tuple<SourceKind, std::uint32_t, std::uint32_t>> used;
    std::set<std::pair<SourceKind, std::uint32_t>> owners;
    for (std::uint32_t item = FIRST_ITEM; item < FIRST_ITEM + ITEMS; ++item)
        for (int s = gen.Int(1, 3); s > 0; --s)
        {
            int const roll = gen.Int(0, 99);
            SourceKind const kind =
                roll < 70 ? SourceKind::Corpse : (roll < 80 ? SourceKind::Skin : SourceKind::Object);
            std::uint32_t owner = kind == SourceKind::Object ? gen.Pick(FIRST_OBJECT, OBJECTS)
                                  : gen.Chance(0.15f)        ? gen.Pick(FIRST_UNSPAWNED, UNSPAWNED)
                                                             : gen.Pick(FIRST_CREATURE, CREATURES);
            if (!used.insert({kind, owner, item}).second)
                continue;
            float const percent = gen.Chance(0.15f) ? gen.Real(0.1f, 1.9f) : gen.Real(2.0f, 100.0f);
            gather.tables[static_cast<std::size_t>(kind)].push_back(MakeLoot(owner, item, percent));
            if (owners.insert({kind, owner}).second)
            {
                gather.owners.push_back({kind, owner, owner});
                if (owner < FIRST_UNSPAWNED)
                {
                    SourceSpawn spawn;
                    spawn.entry = owner;
                    spawn.isObject = kind == SourceKind::Object;
                    gather.spawns.push_back(spawn);
                }
            }
        }
    w.index.sources = SourceTable::Build(gather);

    int const questCount = gen.Int(1, 8);
    for (int q = 0; q < questCount; ++q)
    {
        QuestRecord quest;
        quest.id = FIRST_QUEST + static_cast<std::uint32_t>(q) * 3;
        quest.xpBase = static_cast<std::uint32_t>(gen.Int(0, 2000));
        quest.copperReward = gen.Int(-200, 5000);
        std::int32_t slots = 0;
        int const objectives = gen.Int(1, 4);
        for (int j = 0; j < objectives; ++j)
        {
            int roll = gen.Int(0, 6);
            if (slots >= QuestPlan::KILL_SLOTS && (roll == 0 || roll == 2 || roll == 4 || roll == 5))
                roll = 3;
            std::uint32_t const at = static_cast<std::uint32_t>(quest.objectives.size());
            switch (roll)
            {
                case 0:
                    quest.objectives.push_back(MakeObjective(
                        ObjectiveKind::Kill,
                        gen.Chance(0.15f) ? gen.Pick(FIRST_UNSPAWNED, UNSPAWNED) : gen.Pick(FIRST_CREATURE, CREATURES),
                        static_cast<std::uint32_t>(gen.Int(1, 20)), slots++));
                    break;
                case 1:
                {
                    QuestObjective objective =
                        MakeObjective(ObjectiveKind::Item, gen.Pick(FIRST_ITEM, ITEMS),
                                      static_cast<std::uint32_t>(gen.Int(1, 20)), POI_FIRST_ITEM + j);
                    objective.sourceKinds = SourceKindsOf(w.index.SourcesOf(objective.target));
                    objective.given = gen.Chance(0.05f);
                    quest.objectives.push_back(objective);
                    break;
                }
                case 2:
                    quest.objectives.push_back(MakeObjective(ObjectiveKind::Object, gen.Pick(FIRST_OBJECT, OBJECTS),
                                                             static_cast<std::uint32_t>(gen.Int(1, 10)), slots++));
                    break;
                case 3:
                    quest.objectives.push_back(MakeObjective(ObjectiveKind::Explore, 4000 + at,
                                                             static_cast<std::uint32_t>(gen.Int(0, 1)), POI_NONE));
                    break;
                case 4:
                {
                    QuestObjective objective =
                        MakeObjective(ObjectiveKind::Kill, gen.Pick(FIRST_ENDER, ENDERS), 1, slots++);
                    objective.talk.how = TalkHow::Hello;
                    objective.talk.friendlyTo = TEAM_BOTH;
                    quest.objectives.push_back(objective);
                    break;
                }
                case 5:
                {
                    QuestObjective objective = MakeObjective(ObjectiveKind::Kill, gen.Pick(FIRST_UNSPAWNED, UNSPAWNED),
                                                             static_cast<std::uint32_t>(gen.Int(1, 8)), slots++);
                    objective.use = UseHow::Item;
                    quest.objectives.push_back(objective);
                    QuestUseRule rule;
                    rule.questId = quest.id;
                    rule.objective = at;
                    rule.itemId = USE_ITEM;
                    rule.entries = {gen.Pick(FIRST_CREATURE, CREATURES), gen.Pick(FIRST_CREATURE, CREATURES)};
                    std::sort(rule.entries.begin(), rule.entries.end());
                    w.index.uses.rules.push_back(rule);
                    break;
                }
                default:
                    quest.objectives.push_back(MakeObjective(ObjectiveKind::Turnin, 0, 0, POI_TURNIN));
                    break;
            }
        }
        if (gen.Chance(0.1f))
        {
            quest.event = QuestEvent::Script;
            quest.eventUse.use = UseHow::Spell;
            quest.eventUse.useKind = UseKind::Object;
            QuestUseRule rule;
            rule.questId = quest.id;
            rule.spellId = EVENT_SPELL;
            rule.kind = UseKind::Object;
            rule.entries = {gen.Pick(FIRST_OBJECT, OBJECTS)};
            w.index.uses.rules.push_back(rule);
        }
        for (int e = gen.Int(0, 2); e > 0; --e)
        {
            Home const& h = enderHomes[static_cast<std::size_t>(gen.Int(0, ENDERS - 1))];
            QuestPlace place;
            place.mapId = h.mapId;
            place.x = Mid(h.cellX);
            place.y = Mid(h.cellY);
            place.entry = FIRST_ENDER + static_cast<std::uint32_t>(&h - enderHomes.data());
            quest.enders.push_back(static_cast<std::uint32_t>(w.index.places.size()));
            w.index.places.push_back(place);
        }
        if (gen.Chance(0.1f))
            quest.refused[0] = static_cast<std::uint8_t>(QuestExec::Work::Escort) + 1;
        if (gen.Chance(0.1f))
            quest.refused[1] = static_cast<std::uint8_t>(QuestExec::Work::Event) + 1;
        // WQ38: some quests listed as impossible, some elite, group or dungeon quests
        if (gen.Chance(0.05f))
            quest.impossible = "data";
        if (gen.Chance(0.15f))
        {
            std::uint16_t const kinds[] = {QuestFlag::ELITE, QuestFlag::GROUP, QuestFlag::DUNGEON};
            quest.flags |= kinds[gen.Int(0, 2)];
        }
        if (gen.Chance(0.75f))
        {
            QuestSlot slot;
            slot.quest = quest.id;
            slot.state = gen.Chance(0.2f) ? QuestPlan::SLOT_COMPLETE : 0;
            for (std::uint16_t& counter : slot.counters)
                counter = static_cast<std::uint16_t>(gen.Int(0, 22));
            for (std::size_t i = 0; i < QUEST_ITEMS; ++i)  // QS24a: items held for the item objectives
                slot.items[i] = static_cast<std::uint16_t>(gen.Chance(0.5f) ? 0 : gen.Int(0, 22));
            w.log.push_back(slot);
        }
        w.index.quests.push_back(std::move(quest));
    }
    std::stable_sort(w.index.uses.rules.begin(), w.index.uses.rules.end(),
                     [](QuestUseRule const& a, QuestUseRule const& b)
                     { return std::tie(a.questId, a.objective) < std::tie(b.questId, b.objective); });
    if (gen.Chance(0.1f))
        w.log.push_back({UNKNOWN_QUEST, 0, {}});

    w.mapId = gen.Chance(0.8f) ? MAP_A : MAP_B;
    return w;
}

// The needs a quest's slot must give, worked out again from the step's text
// WQ34: a ready quest gives its hand-in, whatever its kind; an open one that is refused or listed (WQ38) gives nothing,
// an open elite, group or instance quest nothing to a lone bot
bool AnyEnder(QuestIndex const& index, QuestRecord const& quest, std::uint8_t team)
{
    return std::any_of(quest.enders.begin(), quest.enders.end(), [&](std::uint32_t at)
                       { return !index.places[at].otherPhase && !(index.places[at].hostileTo & (1u << team)); });
}

std::size_t ExpectedNeeds(QuestIndex const& index, QuestRecord const& quest, QuestSlot const& slot, std::uint8_t team,
                          std::uint32_t groupSize)
{
    if (slot.state & QuestPlan::SLOT_COMPLETE)
        return AnyEnder(index, quest, team) ? 1 : 0;
    if (quest.refused[team] || !quest.impossible.empty())
        return 0;
    bool const waits =
        (quest.flags & (QuestFlag::ELITE | QuestFlag::GROUP | QuestFlag::DUNGEON | QuestFlag::RAID | QuestFlag::PVP)) !=
        0;
    if (waits && groupSize <= 1)
        return 0;
    std::size_t count = 0;
    for (std::uint32_t at = 0; at < QuestExec::ObjectiveCount(quest); ++at)
    {
        QuestObjective const& objective = QuestExec::ObjectiveAt(quest, at);
        if ((at < quest.objectives.size() && objective.kind == ObjectiveKind::Turnin) || objective.given)
            continue;
        std::uint32_t left = std::max<std::uint32_t>(objective.count, 1);
        if ((objective.kind == ObjectiveKind::Kill || objective.kind == ObjectiveKind::Object) &&
            objective.poiIndex >= 0 && objective.poiIndex < QuestPlan::KILL_SLOTS)
        {
            std::uint32_t const done = slot.counters[static_cast<std::size_t>(objective.poiIndex)];
            left = done >= objective.count ? 0 : objective.count - done;
        }
        std::int32_t const item = objective.poiIndex - POI_FIRST_ITEM;  // QS24a: an item at its count less those held
        if (objective.kind == ObjectiveKind::Item && item >= 0 && item < static_cast<std::int32_t>(slot.items.size()))
        {
            std::uint32_t const held = slot.items[static_cast<std::size_t>(item)];
            left = held >= left ? 0 : left - held;
        }
        count += left ? 1 : 0;
    }
    return count;
}

std::string NeedsText(std::vector<Need> const& needs)
{
    std::string text;
    char line[128];
    for (Need const& need : needs)
    {
        std::snprintf(line, sizeof(line), "%u/%u/%s/%u/%.6f/%.1f:", need.quest, need.objective, NeedKindName(need.kind),
                      need.left, static_cast<double>(need.worthPerCredit), static_cast<double>(need.seconds));
        text += line;
        for (NeedSource const& source : need.sources)
        {
            std::snprintf(line, sizeof(line), "%d.%u.%.6f,", static_cast<int>(source.kind), source.entry,
                          static_cast<double>(source.chance));
            text += line;
        }
        text += "|";
    }
    return text;
}

// The generated logs, every invariant over all of them
void GeneratedLogs(std::uint32_t seed)
{
    Gen gen{std::mt19937(seed)};
    Pricing const pricing{};
    Invariant emptyLog{"the needs of an empty log are empty"};
    Invariant perQuest{
        "a ready quest gives one hand-in at a usable ender, a refused open one none, else one per objective"};
    Invariant needShape{"every need has a count left, a finite worth per credit, its seconds, chances in (0, 1]"};
    Invariant same{"the same input gives the same needs"};
    std::size_t needCount = 0;
    for (std::size_t logIndex = 0; logIndex < LOGS; ++logIndex)
    {
        World w = Generate(gen);
        std::vector<Need> const needs = Needs(w.index, w.log, w.team, pricing, w.groupSize);
        needCount += needs.size();

        emptyLog.Note(Needs(w.index, std::span<QuestSlot const>(), w.team, pricing, w.groupSize).empty(), logIndex,
                      "not empty");

        for (QuestSlot const& slot : w.log)
        {
            QuestRecord const* quest = w.index.Find(slot.quest);
            std::size_t mine = 0;
            std::size_t handIns = 0;
            for (Need const& need : needs)
                if (need.quest == slot.quest)
                {
                    ++mine;
                    handIns += need.kind == NeedKind::HandIn ? 1 : 0;
                }
            std::size_t const expected = quest ? ExpectedNeeds(w.index, *quest, slot, w.team, w.groupSize) : 0;
            bool const ready = quest && (slot.state & QuestPlan::SLOT_COMPLETE);
            perQuest.Note(mine == expected && handIns == (ready ? expected : 0u), logIndex,
                          "quest " + std::to_string(slot.quest) + ": " + std::to_string(mine) + " needs, expected " +
                              std::to_string(expected));
        }
        for (Need const& need : needs)
        {
            bool ok = need.left > 0 && std::isfinite(need.worthPerCredit) && need.worthPerCredit >= 0.0f &&
                      need.seconds > 0.0f;
            for (NeedSource const& source : need.sources)
                ok = ok && source.chance > 0.0f && source.chance <= 1.0f &&
                     (need.kind != NeedKind::Loot || source.chance >= SOURCE_CHANCE_FLOOR);
            needShape.Note(ok, logIndex, "quest " + std::to_string(need.quest));
        }

        same.Note(NeedsText(needs) == NeedsText(Needs(w.index, w.log, w.team, pricing, w.groupSize)), logIndex,
                  "a second call differs");
    }
    std::printf("seed=%u logs=%zu needs=%zu\n", seed, LOGS, needCount);
    for (Invariant const* inv : {&emptyLog, &perQuest, &needShape, &same})
    {
        std::string what = std::string(inv->name) + ": " + std::to_string(inv->checked) + " checks";
        if (inv->broken)
            what += ", " + std::to_string(inv->broken) + " broken, first at log " + std::to_string(inv->firstLog) +
                    " of seed " + std::to_string(seed) + " (" + inv->firstWhat + ")";
        Check(inv->checked > 0 && !inv->broken, what);
    }
}

// Hand-built: a quest index of these records over these loot rows, the item objectives' source kinds filled
QuestIndex FixedIndex(std::vector<QuestRecord> quests, SourceGather const& gather)
{
    QuestIndex index;
    index.sources = SourceTable::Build(gather);
    for (QuestRecord& quest : quests)
        for (QuestObjective& objective : quest.objectives)
            if (objective.kind == ObjectiveKind::Item)
                objective.sourceKinds = SourceKindsOf(index.SourcesOf(objective.target));
    index.quests = std::move(quests);
    return index;
}

QuestRecord MakeQuest(std::uint32_t id, std::uint32_t xp, std::vector<QuestObjective> objectives)
{
    QuestRecord quest;
    quest.id = id;
    quest.xpBase = xp;
    quest.objectives = std::move(objectives);
    return quest;
}

// The research's minute 10 (WQ35-run-fields.md D): Harvest Watchers 20, Goretusk Liver 8, Murloc Eye 3, worked by hand
void MomentTen()
{
    constexpr std::uint32_t WATCHER = 114;
    constexpr std::uint32_t GORETUSK = 157;
    constexpr std::uint32_t MURLOC = 458;
    constexpr std::uint32_t LIVER = 723;
    constexpr std::uint32_t EYE = 730;
    SourceGather gather;
    AddSource(gather, SourceKind::Corpse, GORETUSK, LIVER, 50.0f, true);
    AddSource(gather, SourceKind::Corpse, MURLOC, EYE, 40.0f, true);
    QuestIndex const index =
        FixedIndex({MakeQuest(9, 840, {MakeObjective(ObjectiveKind::Kill, WATCHER, 20, 0)}),
                    MakeQuest(22, 875, {MakeObjective(ObjectiveKind::Item, LIVER, 8, POI_FIRST_ITEM)}),
                    MakeQuest(38, 400, {MakeObjective(ObjectiveKind::Item, EYE, 3, POI_FIRST_ITEM)})},
                   gather);
    std::vector<QuestSlot> const log = {{9, 0, {}}, {22, 0, {}}, {38, 0, {}}};
    std::vector<Need> const needs = Needs(index, log, 0, Pricing{}, ALONE);
    Check(needs.size() == 3 && needs[0].kind == NeedKind::Kill && needs[1].kind == NeedKind::Loot &&
              needs[2].kind == NeedKind::Loot,
          "minute 10: three needs, a kill and two loots");
    if (needs.size() != 3)
        return;
    // Questing-4 QU39: a credit of an untouched quest counts the quest's worth times its share of the work (the work
    // left is the whole); QU38: each quest counts one, whatever its XP
    Check(Near(needs[0].worthPerCredit, 1.0 / 20.0) && Near(needs[1].worthPerCredit, 1.0 / 8.0) &&
              Near(needs[2].worthPerCredit, 1.0 / 3.0),
          "minute 10: a credit counts 0.05, 0.125, 0.333 quests");
    Check(
        needs[1].sources.size() == 1 && needs[1].sources[0].entry == GORETUSK && Near(needs[1].sources[0].chance, 0.5),
        "minute 10: the liver from Goretusks at 50 %");
}

// An item from two sources at different chances: one need that holds both with their chances
void TwoSources()
{
    constexpr std::uint32_t STRONG = 300;
    constexpr std::uint32_t WEAK = 301;
    constexpr std::uint32_t ITEM = 800;
    SourceGather gather;
    AddSource(gather, SourceKind::Corpse, STRONG, ITEM, 60.0f, true);
    AddSource(gather, SourceKind::Corpse, WEAK, ITEM, 10.0f, true);
    QuestIndex const index =
        FixedIndex({MakeQuest(50, 100, {MakeObjective(ObjectiveKind::Item, ITEM, 10, POI_FIRST_ITEM)})}, gather);
    std::vector<QuestSlot> const log = {{50, 0, {}}};
    std::vector<Need> const needs = Needs(index, log, 0, Pricing{}, ALONE);
    auto const chance = [&needs](std::uint32_t entry) -> float
    {
        for (Need const& need : needs)
            for (NeedSource const& source : need.sources)
                if (source.entry == entry)
                    return source.chance;
        return 0.0f;
    };
    Check(needs.size() == 1 && needs[0].left == 10 && needs[0].sources.size() == 2 && Near(chance(STRONG), 0.6) &&
              Near(chance(WEAK), 0.1),
          "two sources at 60 % and 10 %: one need of ten items with both");
}

// WQC15: the need of a use goes to the targets of the rule that the index attached: one that credits comes first
// (q10723: the totems, not the trap), and a rule that the index left off its goal (QuestUseRule::follows) gives none
void AttachedRule()
{
    constexpr std::uint32_t TRAP = 185234;
    constexpr std::uint32_t TOTEM = 185295;
    constexpr std::uint32_t FOE = 22434;
    auto const goal = [](UseHow use, UseKind kind)
    {
        QuestObjective objective = MakeObjective(ObjectiveKind::Kill, FOE, 3, 0);
        objective.use = use;
        objective.useKind = kind;
        return objective;
    };
    auto const rule = [](std::uint32_t quest, std::uint32_t item, UseKind kind, std::uint32_t entry)
    {
        QuestUseRule made;
        made.questId = quest;
        made.objective = 0;
        made.itemId = item;
        made.spellId = item + 1;
        made.kind = kind;
        made.entries = {entry};
        return made;
    };
    QuestIndex index = FixedIndex({MakeQuest(70, 100, {goal(UseHow::Item, UseKind::Focus)}),
                                   MakeQuest(71, 100, {goal(UseHow::None, UseKind::UnitAlive)}),
                                   MakeQuest(72, 100, {goal(UseHow::Item, UseKind::Object)})},
                                  {});
    index.uses.rules = {rule(70, 1, UseKind::Focus, TRAP), rule(70, 2, UseKind::Focus, TOTEM),
                        rule(71, 1, UseKind::Focus, TRAP), rule(72, 1, UseKind::Focus, TRAP),
                        rule(72, 2, UseKind::Object, TOTEM)};
    index.uses.rules[1].credits = true;
    index.uses.rules[2].follows = index.uses.rules[3].follows = true;
    std::vector<QuestSlot> const log = {{70, 0, {}}, {71, 0, {}}, {72, 0, {}}};
    std::vector<Need> const needs = Needs(index, log, 0, Pricing{}, ALONE);
    auto const goesTo = [&needs](std::uint32_t quest, std::uint32_t entry)
    {
        return std::any_of(
            needs.begin(), needs.end(), [quest, entry](Need const& need)
            { return need.quest == quest && need.sources.size() == 1 && need.sources[0].entry == entry; });
    };
    Check(goesTo(70, TOTEM), "a use rule that credits its goal comes before an earlier one that does not");
    Check(!Planner::QuestFields::Detail::UseRuleOf(index, index.quests[1], 0) && goesTo(71, FOE),
          "a goal the index attached no use to has no rule, though the table holds one for it");
    Check(goesTo(72, TOTEM), "a rule the index left off its goal gives way to the attached one");
}

// questing-2 QS.6: a held quest by its colour for the bot: a red one gives no need, its hand-in neither; an orange
// and a green one count a share of their worth; without a bot level no colour is asked
void Colours()
{
    constexpr std::uint32_t MOB = 320;
    auto const quest = [](std::uint32_t id, std::int32_t level)
    {
        // each of standard size for its level: the game's XP grows with the quest's level
        QuestRecord record = MakeQuest(id, static_cast<std::uint32_t>(Take::LevelXp(level)),
                                       {MakeObjective(ObjectiveKind::Kill, MOB, 10, 0)});
        record.level = level;
        return record;
    };
    QuestIndex const index = FixedIndex({quest(70, 20), quest(71, 24), quest(72, 25), quest(73, 16)}, SourceGather{});
    std::vector<QuestSlot> const log = {{70, 0, {}}, {71, 0, {}}, {72, 0, {}}, {73, 0, {}}};
    Pricing at20{};
    at20.level = 20;
    std::vector<Need> const needs = Needs(index, log, 0, at20, ALONE);
    auto const worth = [&](std::uint32_t id) -> float
    {
        for (Need const& need : needs)
            if (need.quest == id)
                return need.worthPerCredit;
        return -1.0f;
    };
    Check(worth(72) < 0.0f, "colours: a red quest gives no need");
    Check(worth(70) > 0.0f && std::fabs(worth(71) - 0.3f * worth(70)) < 1e-4f * worth(70),
          "colours: an orange quest counts 0.3 of a yellow one of its size");
    Check(std::fabs(worth(73) - worth(71)) < 1e-4f * worth(70),
          "colours: a green quest counts as an orange one of its size");
    std::vector<QuestSlot> const ready = {{72, QuestPlan::SLOT_COMPLETE, {}}};
    Check(Needs(index, ready, 0, at20, ALONE).empty(), "colours: a ready red quest waits too");
    Check(Needs(index, log, 0, Pricing{}, ALONE).size() == 4, "colours: no bot level, no colour");
    Check(std::fabs(QuestWorth(index.quests[1], at20, index) - Take::SIDE_COLOUR_SHARE) < 1e-4f &&
              QuestWorth(index.quests[1], Pricing{}, index) == 1.0f,
          "colours: an orange quest counts 0.3 quests; no bot level, one quest (QU38)");
}

// Profession coverage WPC45a: the quest the skill path chose is worked and handed in as a yellow one at every level;
// the same quest without the choice, and another beside it, stay as they were
void CraftQuest()
{
    constexpr std::uint32_t MOB = 320;
    constexpr std::uint32_t CHOSEN = 80;
    constexpr std::uint32_t OTHER = 81;
    for (std::int32_t const level : {10, 17, 25, 30})
    {
        std::string const what = "craft quest of level " + std::to_string(level) + " at 20: ";
        QuestRecord chosen = MakeQuest(CHOSEN, 500, {MakeObjective(ObjectiveKind::Kill, MOB, 10, 0)});
        chosen.level = level;
        chosen.enders = {0};
        QuestRecord other = chosen;
        other.id = OTHER;
        QuestIndex index = FixedIndex({chosen, other}, SourceGather{});
        QuestPlace ender;
        ender.mapId = MAP_A;
        index.places.push_back(ender);
        Pricing plain{};
        plain.level = 20;
        Pricing crafts = plain;
        crafts.craftQuest = CHOSEN;
        float const share = level == 17 ? Take::SIDE_COLOUR_SHARE : 0.0f;
        auto const worths = [&](Pricing const& pricing, std::uint32_t state)
        {
            std::vector<QuestSlot> const log = {{CHOSEN, state, {}}, {OTHER, state, {}}};
            std::pair<float, float> found{-1.0f, -1.0f};  // -1: no need
            for (Need const& need : Needs(index, log, 0, pricing, ALONE))
                (need.quest == CHOSEN ? found.first : found.second) = need.worth;
            return found;
        };
        float const left = level >= 25 ? -1.0f : share;  // a red quest gives no need
        for (std::uint32_t const state : {std::uint32_t(0), std::uint32_t(QuestPlan::SLOT_COMPLETE)})
        {
            std::string const how = state ? "handed in" : "worked";
            Check(worths(crafts, state) == std::pair(1.0f, left), what + how + " as a yellow quest, another as before");
            Check(worths(plain, state) == std::pair(left, left), what + "without the choice " + how + " by its colour");
        }
        std::vector<QuestSlot> const ready = {{CHOSEN, QuestPlan::SLOT_COMPLETE, {}},
                                              {OTHER, QuestPlan::SLOT_COMPLETE, {}}};
        auto const calling = [&](std::uint32_t craftQuest)
        {
            return QuestsNear(index, ready, 0, 20, craftQuest, ALONE, {}, {}, Planner::Place{MAP_A, 0.0f, 0.0f, 0.0f},
                              50.0f, [](std::uint16_t, std::uint16_t) { return true; });
        };
        Check(calling(0) == (level >= 25 ? 0u : 2u) && calling(CHOSEN) == (level >= 25 ? 1u : 2u),
              what + "its hand-in calls the bot back");
    }
}

// QS5 (d): an opener's worth: a quarter of its yellow follow-up's own, one step deep; a red follow-up and one the
// bot can never work add nothing
void ChainWorth()
{
    QuestIndex index;
    auto const quest = [](std::uint32_t id, std::uint32_t creature, std::int32_t level, std::uint32_t next)
    {
        QuestRecord record = MakeQuest(id, 900, {MakeObjective(ObjectiveKind::Kill, creature, 4, 0)});
        record.level = level;
        record.nextInChain = next;
        return record;
    };
    index.quests = {quest(70, 340, 10, 72), quest(71, 341, 10, 0),  quest(72, 340, 10, 0),  quest(73, 341, 10, 74),
                    quest(74, 341, 16, 0),  quest(75, 341, 10, 76), quest(76, 341, 10, 77), quest(77, 341, 10, 0)};
    Pricing pricing;
    pricing.level = 10;
    float const plain = QuestWorth(*index.Find(71), pricing, index);
    Check(plain > 0.0f && Near(QuestWorth(*index.Find(70), pricing, index), 1.25 * plain) &&
              Near(QuestWorth(*index.Find(73), pricing, index), plain) &&
              Near(QuestWorth(*index.Find(75), pricing, index), 1.25 * plain),
          "QS5: an opener adds a quarter of its yellow follow-up's own worth; a red follow-up adds nothing; the "
          "follow-up's own follow-up adds nothing to the opener");
    // A follow-up the bot can never work adds nothing: one for another class, one for another race, a group quest
    std::uint32_t constexpr HUMAN = 1;
    std::uint32_t constexpr WARRIOR = 1;
    std::uint32_t constexpr ROGUE = 4;
    QuestRecord classOnly = quest(79, 341, 10, 0);
    classOnly.classMask = 1u << (WARRIOR - 1);
    QuestRecord raceOnly = quest(81, 341, 10, 0);
    raceOnly.raceMask = 1u << (2 - 1);  // orc
    QuestRecord group = quest(83, 341, 10, 0);
    group.flags = Take::GROUP_FLAGS;
    QuestIndex barred;
    barred.quests = {quest(78, 341, 10, 79), classOnly, quest(80, 341, 10, 81), raceOnly,
                     quest(82, 341, 10, 83), group};
    Pricing rogue = pricing;
    rogue.race = HUMAN;
    rogue.cls = ROGUE;
    Pricing warrior = rogue;
    warrior.cls = WARRIOR;
    Check(Near(QuestWorth(*barred.Find(78), rogue, barred), plain) &&
              Near(QuestWorth(*barred.Find(78), warrior, barred), 1.25 * plain) &&
              Near(QuestWorth(*barred.Find(80), rogue, barred), plain) &&
              Near(QuestWorth(*barred.Find(82), rogue, barred), plain),
          "QS5: a follow-up for another class or race, or a group quest, adds nothing to its opener");
}

// QS5 (d): an upgrade's copper counts at the copper weight by the quest's colour, in yellow quests of the bot's level
// (QU38), so it may lift an orange quest above an equal green one. Questing-4 QU11: it counts by its size up to the
// ceiling, Take::ITEM_CEILING_QUESTS yellow quests, whatever the quest's own worth or colour
void UpgradeWorth()
{
    QuestIndex index;
    auto const quest = [](std::uint32_t id, std::uint32_t creature, std::int32_t level)
    {
        QuestRecord record = MakeQuest(id, 900, {MakeObjective(ObjectiveKind::Kill, creature, 4, 0)});
        record.level = level;
        return record;
    };
    // 85 and 86 yellow, 87 and 88 orange (13 and 14 for a level 10 bot), 89 green (7)
    index.quests = {quest(85, 351, 10), quest(86, 350, 10), quest(87, 351, 13), quest(88, 351, 14), quest(89, 350, 7)};
    constexpr std::uint32_t COPPER = 30;  // tenths of a weighted level: 3 levels closed (SG9)
    constexpr std::uint32_t SMALL = 3;    // below every cap here
    std::vector<std::pair<std::uint32_t, std::uint32_t>> const upgrades = {{85, COPPER}, {87, COPPER}};
    std::vector<std::pair<std::uint32_t, std::uint32_t>> const smallUpgrades = {{87, SMALL}, {88, SMALL}};
    Pricing plain;
    plain.level = 10;
    Pricing pricing = plain;
    pricing.upgrades = upgrades;
    Pricing small = plain;
    small.upgrades = smallUpgrades;
    float const item = static_cast<float>(SMALL) / Take::LAG_UNITS;
    auto const worth = [&index](std::uint32_t id, Pricing const& with)
    { return QuestWorth(*index.Find(id), with, index); };
    Check(Near(worth(86, pricing), worth(86, plain)) &&
              Near(worth(87, small) - worth(87, plain), Take::SIDE_COLOUR_SHARE * item) &&
              Near(worth(88, small) - worth(88, plain), Take::SIDE_COLOUR_SHARE * item),
          "QS5, SG9: an upgrade below its cap adds the levels it closes as quests, by the quest's colour, the same for "
          "orange quests of two levels; a quest without one is unchanged");
    float const whole = static_cast<float>(COPPER) / Take::LAG_UNITS;
    Check(whole > worth(85, plain) && Near(worth(85, pricing) - worth(85, plain), whole),
          "QU11, SG9: a yellow quest's upgrade below the ceiling adds the whole lag it closes, more than the "
          "quest's own worth");
    Pricing behind = small;
    behind.gearBehind = true;
    Check(Near(worth(87, behind) - worth(87, plain), 2.0f * Take::SIDE_COLOUR_SHARE * item) &&
              Near(worth(88, behind) - worth(88, plain), 2.0f * Take::SIDE_COLOUR_SHARE * item),
          "SG9: a bot whose gear is behind counts the upgrade double");
    Check(Near(worth(89, plain), worth(87, plain)) && worth(87, pricing) > worth(89, plain),
          "QS5: an orange quest counts like an equal green one (QU.18), and its upgrade lifts it above");
    // A very large gain: the orange quests rise by the ceiling, not scaled by their colour, above an equal yellow quest
    // (86, 85 without its upgrade)
    Pricing huge = plain;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> const hugeUpgrades = {{87, 10000000}, {88, 10000000}};
    huge.upgrades = hugeUpgrades;
    float const ceiling = Take::ITEM_CEILING_QUESTS;
    Check(Near(worth(87, huge) - worth(87, plain), ceiling) && Near(worth(88, huge) - worth(88, plain), ceiling) &&
              worth(87, huge) > worth(85, plain) && worth(88, huge) > worth(86, plain),
          "QU11: an orange quest's upgrade, however large, adds the ceiling (5 yellow quests of the bot's level) and "
          "lifts it above an equal yellow quest");
}

// The log's needs by kind: a refused quest gives no need; a ready quest is a hand-in at its ender
void Kinds()
{
    constexpr std::uint32_t TALKER = 720;
    constexpr std::uint32_t ENDER = 721;
    QuestObjective talk = MakeObjective(ObjectiveKind::Kill, TALKER, 1, 0);
    talk.talk.how = TalkHow::Select;
    talk.talk.friendlyTo = TEAM_BOTH;
    QuestRecord refused = MakeQuest(72, 300, {MakeObjective(ObjectiveKind::Kill, TALKER, 3, 0)});
    refused.refused[0] = static_cast<std::uint8_t>(QuestExec::Work::Escort) + 1;
    QuestRecord ready = MakeQuest(73, 300, {MakeObjective(ObjectiveKind::Kill, TALKER, 3, 0)});
    ready.enders = {0, 1, 2};
    // questing-3 QT7: every ender of this one is hostile to the bot's side
    QuestRecord unwelcome = MakeQuest(74, 300, {MakeObjective(ObjectiveKind::Kill, TALKER, 3, 0)});
    unwelcome.enders = {1};
    QuestIndex index = FixedIndex({MakeQuest(70, 300, {MakeObjective(ObjectiveKind::Explore, 4001, 0, POI_NONE), talk}),
                                   refused, ready, unwelcome},
                                  SourceGather{});
    QuestPlace place;
    place.mapId = MAP_A;
    place.x = Mid(1);
    place.y = Mid(1);
    place.entry = ENDER;
    index.places.push_back(place);
    place.entry = ENDER + 1;
    place.hostileTo = 1u << 0;
    index.places.push_back(place);
    place.entry = ENDER + 2;
    place.hostileTo = 0;
    place.otherPhase = true;
    index.places.push_back(place);
    std::vector<QuestSlot> const log = {{70, 0, {}},
                                        {72, 0, {}},
                                        {73, QuestPlan::SLOT_COMPLETE, {3, 0, 0, 0}},
                                        {74, QuestPlan::SLOT_COMPLETE, {3, 0, 0, 0}}};
    std::vector<Need> const needs = Needs(index, log, 0, Pricing{}, ALONE);
    Check(needs.size() == 3 && needs[0].kind == NeedKind::Explore && needs[1].kind == NeedKind::Talk &&
              needs[1].sources.size() == 1 && needs[1].sources[0].entry == TALKER &&
              needs[2].kind == NeedKind::HandIn && needs[2].objective == HAND_IN && needs[2].sources.size() == 1 &&
              needs[2].sources[0].entry == ENDER && needs[2].seconds == QuestPlan::TURNIN_SECONDS &&
              Near(needs[2].worthPerCredit, 1.0),
          "explore and talk listed, the refused quest left out, the ready one a hand-in at its usable ender only, none "
          "where every ender is hostile");
    std::vector<QuestSlot> const done = {{70, 0, {}, {}, true}};
    std::vector<Need> const explored = Needs(index, done, 0, Pricing{}, ALONE);
    Check(explored.size() == 1 && explored[0].kind == NeedKind::Talk,
          "an explored slot has no explore need, its other objectives still have theirs");

    // The same flag of the log closes an event that a use rule completes, whose objective is no exploration
    QuestRecord event = MakeQuest(75, 300, {MakeObjective(ObjectiveKind::Kill, TALKER, 3, 0)});
    event.event = QuestEvent::Script;
    event.eventUse.talk = {TalkHow::Select, 0, 0, TEAM_BOTH, TALKER};
    QuestIndex const events = FixedIndex({event}, SourceGather{});
    std::vector<QuestSlot> slots = {{75, 0, {}, {}, false}};
    std::vector<Need> const before = Needs(events, slots, 0, Pricing{}, ALONE);
    float const whole = WorkLeft(events.quests[0], slots[0]);
    slots[0].explored = true;
    std::vector<Need> const after = Needs(events, slots, 0, Pricing{}, ALONE);
    Check(before.size() == 2 && Near(whole, 1.0) && after.size() == 1 && after[0].kind == NeedKind::Kill &&
              Near(WorkLeft(events.quests[0], slots[0]), 0.5),
          "a finished event has no need and leaves the work, the open kill stays");

    // Outdoor-pvp-objectives WOP15: a held objective's quest is the visit's work; only its hand-in is the route's
    for (QuestRecord& quest : index.quests)
        quest.flags |= QuestFlag::PVP | QuestFlag::DAILY;
    std::vector<Need> const visits = Needs(index, log, 0, Pricing{}, ALONE);
    Check(visits.size() == 1 && visits[0].quest == 73 && visits[0].kind == NeedKind::HandIn,
          "a held PvP daily gives no need, a complete one its hand-in");
}

// Questing-4 QU25: an event beaten out of its giver (q1640) is one talk need, its source the giver
void Beat()
{
    constexpr std::uint32_t GIVER = 6090;
    QuestRecord beat = MakeQuest(1640, 300, {});
    beat.event = QuestEvent::Script;
    beat.eventUse.talk = {TalkHow::Beat, 0, 0, TEAM_BOTH, GIVER};
    beat.eventUse.seek = {GIVER};
    AreaPoint area;
    area.mapId = MAP_A;
    area.x = Mid(1);
    area.y = Mid(1);
    area.points = 1;
    beat.eventUse.areas = {area};
    QuestIndex const index = FixedIndex({beat}, SourceGather{});
    std::vector<QuestSlot> const log = {{1640, 0, {}}};
    std::vector<Need> const needs = Needs(index, log, 0, Pricing{}, ALONE);
    Check(needs.size() == 1 && needs[0].kind == NeedKind::Talk && needs[0].objective == 0 &&
              needs[0].sources.size() == 1 && needs[0].sources[0].kind == FieldKind::Creature &&
              needs[0].sources[0].entry == GIVER,
          "a beaten giver's event is one talk need, its source the giver");
}

// Questing-coverage WQC1: a kill credit another creature's talk gives is a talk need at that creature
void OtherTalker()
{
    constexpr std::uint32_t TARGET = 15221;
    constexpr std::uint32_t TALKER = 15171;
    QuestObjective told = MakeObjective(ObjectiveKind::Kill, TARGET, 1, 0);
    told.talk = {TalkHow::Select, 6540, 0, TEAM_BOTH, TALKER};
    QuestIndex const index = FixedIndex({MakeQuest(8304, 300, {told})}, SourceGather{});
    std::vector<QuestSlot> const log = {{8304, 0, {}}};
    std::vector<Need> const needs = Needs(index, log, 0, Pricing{}, ALONE);
    Check(needs.size() == 1 && needs[0].kind == NeedKind::Talk && needs[0].sources.size() == 1 &&
              needs[0].sources[0].entry == TALKER,
          "a credit another creature's talk gives is sought at that creature alone");
}

// Questing-4 QU39 (QU.19): what a stop counts of a quest's worth (1 here): a credit the quest's worth times its share
// of the work over the work left (at least PULL_FLOOR), a hand-in the worth in full, a take nothing
void Steps()
{
    constexpr std::uint32_t WOLF = 320;
    QuestRecord worked = MakeQuest(
        90, 1000,
        {MakeObjective(ObjectiveKind::Kill, WOLF, 4, 0), MakeObjective(ObjectiveKind::Explore, 4002, 0, POI_NONE)});
    worked.givers = {0};
    worked.enders = {0};
    QuestRecord bare = MakeQuest(91, 1000, {});
    bare.givers = {0};
    bare.enders = {0};
    QuestIndex index = FixedIndex({worked, bare}, SourceGather{});
    QuestPlace giver;
    giver.mapId = MAP_A;
    giver.x = Mid(0);
    giver.y = Mid(0);
    giver.entry = FIRST_ENDER;
    index.places.push_back(giver);
    std::vector<QuestSlot> const open = {{90, 0, {}}};
    std::vector<QuestSlot> const ready = {{90, QuestPlan::SLOT_COMPLETE, {4, 0, 0, 0}},
                                          {91, QuestPlan::SLOT_COMPLETE, {}}};
    std::vector<Need> const credits = Needs(index, open, 0, Pricing{}, ALONE);
    std::vector<Need> const handIns = Needs(index, ready, 0, Pricing{}, ALONE);
    std::optional<Need> const take = TakeNeed(index, index.quests[0], 0, Pricing{});
    std::optional<Need> const bareTake = TakeNeed(index, index.quests[1], 0, Pricing{});
    Check(credits.size() == 2 && credits[0].left == 4 && Near(credits[0].worthPerCredit, 0.125) &&
              credits[1].left == 1 && Near(credits[1].worthPerCredit, 0.5),
          "steps: an untouched quest's credits count their share of the work: a wolf 1/8 (four of two objectives), "
          "the explore 1/2");
    // Three wolves done: the work left is (1/4 + 1) / 2 = 0.625, so a credit counts 1/0.625 of its share; the route's
    // advance (Repull) reads the same from the needs' counts left
    std::vector<QuestSlot> const begun = {{90, 0, {3, 0, 0, 0}}};
    std::vector<Need> const pulled = Needs(index, begun, 0, Pricing{}, ALONE);
    std::vector<Need> advanced = credits;
    advanced[0].left = 1;
    Repull(advanced, 90);
    Check(pulled.size() == 2 && Near(pulled[0].worthPerCredit, 0.2) && Near(pulled[1].worthPerCredit, 0.8) &&
              Near(pulled[0].workLeft, 0.625) && Near(advanced[0].worthPerCredit, pulled[0].worthPerCredit) &&
              Near(advanced[1].worthPerCredit, pulled[1].worthPerCredit) && Near(advanced[0].workLeft, 0.625),
          "steps: three of four wolves done, a wolf counts 0.2 and the explore 0.8, as the route's advance reads them");
    Check(Near(PullPerCredit(1.0f, 0.125f, 0.1f), 0.5) && Near(PullPerCredit(1.0f, 0.125f, 0.5f), 0.25),
          "steps: the work left divides at least by PULL_FLOOR");
    Check(handIns.size() == 2 && Near(handIns[0].worthPerCredit, 1.0) && Near(handIns[1].worthPerCredit, 1.0),
          "steps: a hand-in counts the quest's worth in full, with or without an objective");
    Check(take && take->kind == NeedKind::Take && take->objective == TAKE && take->left == 1 &&
              take->worthPerCredit == 0.0f && Near(take->worth, 1.0) && take->sources.size() == 1 &&
              take->sources[0].entry == FIRST_ENDER && bareTake && bareTake->worthPerCredit == 0.0f,
          "steps: the take counts nothing itself at the giver");
}

// The take rule the generated logs are held to: a quest Take::May allows, with a giver the bot takes it at, gives one
// need if it has a worth (TakeNeed gives none for a quest that counts for nothing)
bool TakeRuled(bool refused, bool giver, float worth, std::size_t mine)
{
    return mine == (!refused && giver && worth > 0.0f ? 1u : 0u);
}

// WQ17b: an explore with a place in the index gives a need that carries it, one without a need without a place; the
// takes are the quests given near the bot that the rules allow, at their givers
void PlacesAndTakes()
{
    QuestObjective placedExplore = MakeObjective(ObjectiveKind::Explore, 4003, 0, POI_NONE);
    AreaPoint area;
    area.mapId = MAP_A;
    area.x = Mid(3);
    area.y = Mid(3);
    area.radius = 20.0f;
    area.points = 1;
    placedExplore.areas.push_back(area);
    QuestIndex const index =
        FixedIndex({MakeQuest(100, 500, {placedExplore, MakeObjective(ObjectiveKind::Explore, 4004, 0, POI_NONE)})},
                   SourceGather{});
    std::vector<QuestSlot> const log = {{100, 0, {}}};
    std::vector<Need> const needs = Needs(index, log, 0, Pricing{}, ALONE);
    Check(needs.size() == 2 && needs[0].places.size() == 1 && needs[1].places.empty(),
          "places: an explore with a place in the index carries it, one without has none");

    QuestGather gather;
    QuestRecord high = MakeQuest(111, 400, {});
    high.minLevel = 30;
    QuestRecord elite = MakeQuest(115, 400, {});
    elite.flags = QuestFlag::ELITE;
    gather.quests = {MakeQuest(110, 400, {}), high, MakeQuest(112, 400, {}), MakeQuest(113, 400, {}),
                     MakeQuest(114, 400, {}), elite};
    QuestPlace near;
    near.mapId = MAP_A;
    near.x = Mid(0);
    near.y = Mid(0);
    near.entry = 750;
    QuestPlace away = near;
    away.x = Mid(40);
    away.entry = 751;
    gather.places = {near, away};
    gather.relations = {{110, 750, false, false},
                        {111, 750, false, false},
                        {112, 750, false, false},
                        {113, 751, false, false},
                        {115, 750, false, false}};  // 114: only an item starts it
    QuestIndex const built = QuestIndex::Build(gather);
    std::vector<std::uint32_t> const candidates = TakeCandidates(built, MAP_A, Mid(0), Mid(0), 200.0f);
    std::array<std::uint32_t, 1> const inLog = {112};
    std::vector<std::uint32_t> const answer = TakeFixture::Answer(built, HUMAN, 1, 10, {}, inLog);
    Take::Facts facts;
    facts.race = HUMAN;
    facts.level = 10;
    facts.eliteGroup = true;
    facts.inLog = inLog;
    facts.takeable = answer;
    std::vector<Need> const takes = TakeNeeds(built, facts, MAP_A, candidates, Pricing{});
    Check(candidates == std::vector<std::uint32_t>{110, 111, 112, 115} && takes.size() == 1 && takes[0].quest == 110 &&
              takes[0].kind == NeedKind::Take && takes[0].sources.size() == 1 && takes[0].sources[0].entry == 750 &&
              takes[0].worthPerCredit == 0.0f,
          "takes: of the quests given near the bot the one the rules allow (not too low, in the log or elite)");

    // Forty givers in a row, a hundred yards apart, one quest each: only the one within the radius is a candidate
    QuestGather wide;
    for (std::uint32_t i = 0; i < 40; ++i)
    {
        wide.quests.push_back(MakeQuest(200 + i, 400, {}));
        QuestPlace place = near;
        place.x = Mid(0) + 100.0f * static_cast<float>(i + 1);
        place.entry = 800 + i;
        wide.places.push_back(place);
        wide.relations.push_back({200 + i, 800 + i, false, false});
    }
    QuestIndex const row = QuestIndex::Build(wide);
    Check(TakeCandidates(row, MAP_A, Mid(0), Mid(0), 150.0f) == std::vector<std::uint32_t>{200},
          "take candidates: of givers a hundred yards apart only the one within the radius");

    // WQC10, log 481 of seed 20261124 at module 40561370: a quest that pays money and no experience, its first giver
    // hostile to the bot's side and its second usable
    QuestRecord unpaid = MakeQuest(22, 0, {});
    unpaid.minLevel = 25;
    unpaid.level = 27;
    unpaid.copperReward = 3538;
    QuestGather money;
    money.quests = {unpaid};
    QuestPlace hostile = near;
    hostile.entry = 703;
    hostile.hostileTo = 2;
    QuestPlace friendly = near;
    friendly.entry = 706;
    money.places = {hostile, friendly};
    money.relations = {{22, 703, false, false}, {22, 706, false, false}};
    QuestIndex const paid = QuestIndex::Build(money);
    std::vector<std::uint32_t> const allowed = TakeFixture::Answer(paid, ORC, 1, 28, {}, {});
    Take::Facts orc;
    orc.race = ORC;
    orc.level = 28;
    orc.takeable = allowed;
    std::array<std::uint32_t, 1> const only = {22};
    bool const refused = Take::May(*paid.Find(22), orc).has_value();
    std::size_t const given = TakeNeeds(paid, orc, MAP_A, only, Pricing{}).size();
    Check(!refused && TakeRuled(refused, true, QuestWorth(*paid.Find(22), Pricing{}, paid), given),
          "takes: a quest that pays no experience has no worth and gives no need");
}

// WQ17b: the generated worlds again (their own stream of the seed) with givers, the take rules' fields and objective
// places added: the counts and the takes over every log
// WQ38, WQ34: a quest on the list of impossible quests gives no objective need; an elite, group or dungeon quest gives
// a lone bot none and a party all of them; a ready quest of any of them gives its hand-in. A given-up quest gives none,
// its ready hand-in neither (a failed hand-in is a give-up: no trip back to the ender)
void ListedAndAlone()
{
    constexpr std::uint32_t BOAR = 101;
    QuestRecord listed = MakeQuest(40, 400, {MakeObjective(ObjectiveKind::Kill, BOAR, 5, 0)});
    listed.impossible = "far_trip";
    QuestRecord elite = MakeQuest(41, 400, {MakeObjective(ObjectiveKind::Kill, BOAR, 5, 0)});
    elite.flags = QuestFlag::ELITE;
    QuestRecord group = MakeQuest(42, 400, {MakeObjective(ObjectiveKind::Kill, BOAR, 5, 0)});
    group.flags = QuestFlag::GROUP;
    QuestRecord dungeon = MakeQuest(43, 400, {MakeObjective(ObjectiveKind::Kill, BOAR, 5, 0)});
    dungeon.flags = QuestFlag::DUNGEON;
    QuestRecord plain = MakeQuest(44, 400, {MakeObjective(ObjectiveKind::Kill, BOAR, 5, 0)});
    for (QuestRecord* quest : {&listed, &elite, &group, &dungeon, &plain})
        quest->enders = {0};
    QuestIndex index = FixedIndex({listed, elite, group, dungeon, plain}, SourceGather{});
    index.places.push_back(QuestPlace{});
    std::vector<QuestSlot> const open = {{40, 0, {}}, {41, 0, {}}, {42, 0, {}}, {43, 0, {}}, {44, 0, {}}};
    std::vector<QuestSlot> const ready = {{40, QuestPlan::SLOT_COMPLETE, {}},
                                          {41, QuestPlan::SLOT_COMPLETE, {}},
                                          {42, QuestPlan::SLOT_COMPLETE, {}},
                                          {43, QuestPlan::SLOT_COMPLETE, {}},
                                          {44, QuestPlan::SLOT_COMPLETE, {}}};
    auto const quests = [](std::vector<Need> const& needs)
    {
        std::vector<std::uint32_t> ids;
        for (Need const& need : needs)
            ids.push_back(need.quest);
        return ids;
    };
    Check(quests(Needs(index, open, 0, Pricing{}, ALONE)) == std::vector<std::uint32_t>{44},
          "listed and alone: a lone bot's open needs are the plain quest's only");
    Check(quests(Needs(index, open, 0, Pricing{}, 2)) == std::vector<std::uint32_t>{41, 42, 43, 44},
          "listed and alone: a bot in a group of two works the elite, group and dungeon quests too, never the listed");
    std::vector<Need> const handIns = Needs(index, ready, 0, Pricing{}, ALONE);
    Check(
        quests(handIns) == std::vector<std::uint32_t>{40, 41, 42, 43, 44} &&
            std::all_of(handIns.begin(), handIns.end(), [](Need const& need) { return need.kind == NeedKind::HandIn; }),
        "listed and alone: a lone bot hands in every ready quest, a listed or flagged one too");
    std::vector<std::uint32_t> const givenUp = {40, 42, 44};
    Check(quests(Needs(index, open, 0, Pricing{}, 2, givenUp)) == std::vector<std::uint32_t>{41, 43},
          "given up: a given-up quest gives no need");
    Check(quests(Needs(index, ready, 0, Pricing{}, ALONE, givenUp)) == std::vector<std::uint32_t>{41, 43},
          "given up: a given-up quest gives no hand-in");
    // questing-2 QS30: a quest every ender of which is inside a dungeon gives a lone bot neither
    QuestRecord inside = MakeQuest(45, 400, {MakeObjective(ObjectiveKind::Kill, BOAR, 5, 0)});
    inside.flags = QuestFlag::DUNGEON_ENDER;
    inside.enders = {0};
    QuestIndex inner = FixedIndex({inside}, SourceGather{});
    inner.places.push_back(QuestPlace{});
    std::vector<QuestSlot> const unfinished = {{45, 0, {}}};
    std::vector<QuestSlot> const finished = {{45, QuestPlan::SLOT_COMPLETE, {}}};
    Check(Needs(inner, unfinished, 0, Pricing{}, ALONE).empty() && Needs(inner, finished, 0, Pricing{}, ALONE).empty(),
          "dungeon ender: a lone bot has no objective need and no hand-in");
    std::vector<Need> const grouped = Needs(inner, finished, 0, Pricing{}, 2);
    Check(quests(Needs(inner, unfinished, 0, Pricing{}, 2)) == std::vector<std::uint32_t>{45} && grouped.size() == 1 &&
              grouped[0].kind == NeedKind::HandIn,
          "dungeon ender: a grouped bot works it and hands it in");
}

void GeneratedSteps(std::uint32_t seed)
{
    Gen gen{std::mt19937(seed + 1)};
    Pricing const pricing{};
    Invariant sums{
        "an untouched quest's credits count its worth in all, its hand-in the worth in full, its take nothing"};
    Invariant handIn{"a ready quest's hand-in counts at least one of its credits"};
    Invariant takeLog{"a quest in the log gives no take"};
    Invariant takeRule{
        "a quest Take::May refuses gives no need, one it allows that has a worth, with a giver on the map it takes at "
        "(LT1a2), exactly one"};
    std::size_t takeCount = 0;
    std::size_t refusedCount = 0;
    for (std::size_t logIndex = 0; logIndex < LOGS; ++logIndex)
    {
        World w = Generate(gen);
        int const level = w.level;
        for (QuestRecord& quest : w.index.quests)
        {
            for (int g = gen.Int(0, 2); g > 0; --g)
            {
                QuestPlace place;
                place.mapId = gen.Chance(0.8f) ? MAP_A : MAP_B;
                place.x = Mid(gen.Int(CELL_LOW, CELL_HIGH));
                place.y = Mid(gen.Int(CELL_LOW, CELL_HIGH));
                place.entry = gen.Pick(FIRST_ENDER, ENDERS);
                place.hostileTo = gen.Chance(0.1f) ? static_cast<std::uint8_t>(1u << w.team) : std::uint8_t{0};
                place.otherPhase = gen.Chance(0.05f);
                quest.givers.push_back(static_cast<std::uint32_t>(w.index.places.size()));
                w.index.places.push_back(place);
            }
            quest.minLevel = static_cast<std::uint32_t>(std::max(1, level - gen.Int(-1, 6)));
            quest.level = gen.Chance(0.1f) ? -1 : std::max(1, level + gen.Int(-6, 4));
            if (gen.Chance(0.1f))
                quest.flags |= QuestFlag::ELITE;
            if (gen.Chance(0.05f))
                quest.flags |= QuestFlag::REPEATABLE;
            if (gen.Chance(0.2f))
                quest.exclusiveGroup = gen.Int(1, 3);
            if (gen.Chance(0.2f))
                quest.prev = (gen.Chance(0.5f) ? 1 : -1) * static_cast<std::int32_t>(FIRST_QUEST + 3 * gen.Int(0, 7));
            for (QuestObjective& objective : quest.objectives)
                for (int a = gen.Chance(0.5f) ? gen.Int(1, 2) : 0; a > 0; --a)
                {
                    AreaPoint area;
                    area.mapId = gen.Chance(0.8f) ? MAP_A : MAP_B;
                    area.x =
                        (static_cast<float>(gen.Int(CELL_LOW, CELL_HIGH)) + gen.Real(0.01f, 0.99f)) * FIELD_CELL_YARDS;
                    area.y =
                        (static_cast<float>(gen.Int(CELL_LOW, CELL_HIGH)) + gen.Real(0.01f, 0.99f)) * FIELD_CELL_YARDS;
                    area.radius = gen.Real(5.0f, 60.0f);
                    area.points = 1;
                    area.notTeams = gen.Chance(0.1f) ? static_cast<std::uint8_t>(1u << w.team) : std::uint8_t{0};
                    objective.areas.push_back(area);
                }
        }
        std::vector<std::uint32_t> inLog;
        for (QuestSlot const& slot : w.log)
            inLog.push_back(slot.quest);
        std::sort(inLog.begin(), inLog.end());
        inLog.erase(std::unique(inLog.begin(), inLog.end()), inLog.end());
        std::vector<std::uint32_t> rewarded;
        std::vector<std::uint32_t> givenUp;
        std::vector<std::uint32_t> candidates;
        for (QuestRecord const& quest : w.index.quests)
        {
            candidates.push_back(quest.id);
            if (std::binary_search(inLog.begin(), inLog.end(), quest.id))
                continue;
            if (gen.Chance(0.2f))
                rewarded.push_back(quest.id);
            else if (gen.Chance(0.1f))
                givenUp.push_back(quest.id);
        }
        candidates.push_back(UNKNOWN_QUEST);
        std::vector<std::uint32_t> const answer =
            TakeFixture::Answer(w.index, w.team ? ORC : HUMAN, 1, w.level, rewarded, inLog);
        Take::Facts facts;
        facts.race = w.team ? ORC : HUMAN;
        facts.level = w.level;
        facts.eliteGroup = gen.Chance(0.5f);
        facts.rewarded = rewarded;
        facts.inLog = inLog;
        facts.givenUp = givenUp;
        facts.takeable = answer;
        Take::Facts strict = facts;
        strict.eliteGroup = false;
        std::vector<Need> const takes = TakeNeeds(w.index, facts, w.mapId, candidates, pricing);
        takeCount += takes.size();

        for (QuestRecord const& quest : w.index.quests)
        {
            std::size_t mine = 0;
            for (Need const& take : takes)
                mine += take.quest == quest.id ? 1 : 0;
            bool giver = false;
            for (std::uint32_t const at : quest.givers)
            {
                QuestPlace const& place = w.index.places[at];
                // LT1a2: below 10 only a giver in the race's start zone, a class quest's anywhere (the generated
                // places have no zone: none counts then)
                giver = giver || (place.mapId == w.mapId && !place.otherPhase && !(place.hostileTo & (1u << w.team)) &&
                                  FarTaste::TakesIn(place.zoneId, facts.race, facts.level, quest.classMask != 0));
            }
            std::optional<Take::Reason> const why = Take::May(quest, strict);
            refusedCount += why ? 1 : 0;
            takeRule.Note(TakeRuled(why.has_value(), giver, QuestWorth(quest, pricing, w.index), mine), logIndex,
                          "quest " + std::to_string(quest.id));
            if (std::binary_search(inLog.begin(), inLog.end(), quest.id))
                takeLog.Note(mine == 0, logIndex, "quest " + std::to_string(quest.id));

            if (RefusedFor(quest, w.team) || Listed(quest))
                continue;
            float const worth = QuestWorth(quest, pricing, w.index);
            std::array<QuestSlot, 1> const open = {QuestSlot{quest.id, 0, {}}};
            std::array<QuestSlot, 1> const ready = {QuestSlot{quest.id, QuestPlan::SLOT_COMPLETE, {}}};
            std::vector<Need> const credits = Needs(w.index, open, w.team, pricing, PARTY);
            std::vector<Need> const handIns = Needs(w.index, ready, w.team, pricing, PARTY);
            std::optional<Need> const take = TakeNeed(w.index, quest, w.team, pricing);
            double sum = 0.0;
            float most = 0.0f;
            for (Need const& need : credits)
            {
                sum += static_cast<double>(need.left) * need.worthPerCredit;
                most = std::max(most, need.worthPerCredit);
            }
            bool const ender = AnyEnder(w.index, quest, w.team);
            double const scale = std::max(1.0, std::fabs(static_cast<double>(worth)));
            sums.Note(
                handIns.size() == (ender ? 1u : 0u) && (credits.empty() || std::fabs(sum - worth) <= 1e-3 * scale) &&
                    (handIns.empty() || handIns[0].worthPerCredit == worth) && (!take || take->worthPerCredit == 0.0f),
                logIndex, "quest " + std::to_string(quest.id));
            if (worth > 0.0f && !credits.empty() && handIns.size() == 1)
                handIn.Note(handIns[0].worthPerCredit >= most, logIndex, "quest " + std::to_string(quest.id));
        }
    }
    std::printf("steps seed=%u logs=%zu takes=%zu refused takes=%zu\n", seed, LOGS, takeCount, refusedCount);
    for (Invariant const* inv : {&sums, &handIn, &takeLog, &takeRule})
    {
        std::printf("  %s: %u checks\n", inv->name, inv->checked);
        std::string what = std::string(inv->name) + ": " + std::to_string(inv->checked) + " checks";
        if (inv->broken)
            what += ", " + std::to_string(inv->broken) + " broken, first at log " + std::to_string(inv->firstLog) +
                    " of seed " + std::to_string(seed) + " (" + inv->firstWhat + ")";
        Check(inv->checked > 0 && !inv->broken, what);
    }
}

// QS24a (QS.25): a kill is worth the chance times one credit's worth, summed over the open needs its kind serves.
// Three quests of equal worth W: 2 tusks (boars at 20 %, bears at 40 %), 10 wolves, 10 boars
void KillWorth()
{
    constexpr std::uint32_t BOAR = 610;
    constexpr std::uint32_t BEAR = 611;
    constexpr std::uint32_t WOLF = 612;
    constexpr std::uint32_t TUSK = 910;
    constexpr std::uint32_t TUSKS = 61;
    constexpr std::uint32_t WOLVES = 62;
    constexpr std::uint32_t BOARS = 63;
    constexpr std::uint32_t XP = 500;
    SourceGather gather;
    AddSource(gather, SourceKind::Corpse, BOAR, TUSK, 20.0f, true);
    AddSource(gather, SourceKind::Corpse, BEAR, TUSK, 40.0f, true);
    QuestIndex const index =
        FixedIndex({MakeQuest(TUSKS, XP, {MakeObjective(ObjectiveKind::Item, TUSK, 2, POI_FIRST_ITEM)}),
                    MakeQuest(WOLVES, XP, {MakeObjective(ObjectiveKind::Kill, WOLF, 10, 0)}),
                    MakeQuest(BOARS, XP, {MakeObjective(ObjectiveKind::Kill, BOAR, 10, 0)})},
                   gather);
    double const worth = QuestWorth(*index.Find(TUSKS), Pricing{}, index);
    auto const needsOf = [&index](std::vector<QuestSlot> const& log) { return Needs(index, log, 0, Pricing{}, ALONE); };
    auto const of = [](KillValues const& values, std::uint32_t entry) { return values.Of(FieldKind::Creature, entry); };

    KillValues const user(needsOf({{TUSKS, 0, {}}, {WOLVES, 0, {}}}));
    Check(worth > 0.0 && Near(of(user, BOAR), 0.1 * worth) && Near(of(user, WOLF), 0.1 * worth),
          "kill worth: 2 items at 20 % and 10 kills of untouched quests of equal worth both give 0.1 of the worth a "
          "kill");
    Check(Near(of(user, BEAR), 2.0 * of(user, BOAR)), "kill worth: a kind at 40 % is worth twice one at 20 %");

    KillValues const both(needsOf({{TUSKS, 0, {}}, {BOARS, 0, {}}}));
    KillValues const boars(needsOf({{BOARS, 0, {}}}));
    Check(Near(of(both, BOAR), of(user, BOAR) + of(boars, BOAR)) && Near(of(both, BOAR), 0.2 * worth),
          "kill worth: a kind that serves a kill need and a drop is worth their sum");

    QuestSlot full{TUSKS, 0, {}};
    full.items[0] = 2;
    QuestSlot killed{WOLVES, 0, {}};
    killed.counters[0] = 10;
    std::vector<Need> const filled = needsOf({full, killed});
    Need empty;
    empty.quest = WOLVES;
    empty.objective = 0;
    empty.kind = NeedKind::Kill;
    empty.sources = {{FieldKind::Creature, WOLF, 1.0f}};
    empty.worthPerCredit = 10.0f;
    Need handIn = empty;
    handIn.objective = HAND_IN;
    handIn.kind = NeedKind::HandIn;
    handIn.left = 1;
    Need take = handIn;
    take.objective = TAKE;
    take.kind = NeedKind::Take;
    std::vector<Need> const none = {empty, handIn, take};
    Check(filled.empty() && of(KillValues(filled), BOAR) == 0.0f && of(KillValues(none), WOLF) == 0.0f,
          "kill worth: a need with nothing left adds nothing (a hand-in's and a take's visits neither)");

    QuestSlot one{TUSKS, 0, {}};
    one.items[0] = 1;
    QuestSlot other{TUSKS, 0, {}};
    other.items[1] = 2;  // held for another item objective
    std::vector<Need> const held = needsOf({one});
    std::vector<Need> const elsewhere = needsOf({other});
    Check(held.size() == 1 && held[0].left == 1 && Near(of(KillValues(held), BOAR), 0.2 * worth) &&
              elsewhere.size() == 1 && elsewhere[0].left == 2,
          "kill worth: an item held lowers the count left and pulls the rest (questing-4 QU39)");

    Check(SecondsPerTarget(FieldKind::Creature) == QuestPlan::KILL_SECONDS &&
              SecondsPerTarget(FieldKind::Object) == QuestPlan::OBJECT_SECONDS,
          "kill worth: a kill and an item's kill cost the same seconds, an object's use its own");
}

// QS24a (QS.24): an item from 100 source creature kinds is not wide, from 101 it is; every kind at or above the chance
// floor counts, spawned or not, and a wide need's kinds have a value
void WideNeeds()
{
    constexpr std::uint32_t NARROW = 920;
    constexpr std::uint32_t WIDE = 921;
    constexpr std::uint32_t FIRST_NARROW = 10000;
    constexpr std::uint32_t FIRST_WIDE = 20000;
    constexpr std::uint32_t KINDS = static_cast<std::uint32_t>(WIDE_SOURCES);
    SourceGather gather;
    for (std::uint32_t i = 0; i < KINDS; ++i)
        AddSource(gather, SourceKind::Corpse, FIRST_NARROW + i, NARROW, 5.0f, i % 2 == 0);
    AddSource(gather, SourceKind::Corpse, FIRST_NARROW + KINDS, NARROW, 1.0f, true);  // under the floor
    for (std::uint32_t i = 0; i <= KINDS; ++i)
        AddSource(gather, SourceKind::Corpse, FIRST_WIDE + i, WIDE, 5.0f, i % 2 == 0);
    QuestIndex const index =
        FixedIndex({MakeQuest(71, 300, {MakeObjective(ObjectiveKind::Item, NARROW, 5, POI_FIRST_ITEM)}),
                    MakeQuest(72, 300, {MakeObjective(ObjectiveKind::Item, WIDE, 5, POI_FIRST_ITEM)})},
                   gather);
    std::vector<QuestSlot> const log = {{71, 0, {}}, {72, 0, {}}};
    std::vector<Need> const needs = Needs(index, log, 0, Pricing{}, ALONE);
    Check(needs.size() == 2 && needs[0].sources.size() == KINDS && !needs[0].wide &&
              needs[1].sources.size() == KINDS + 1 && needs[1].wide,
          "wide needs: an item with 100 source kinds is not wide, one with 101 is");
    if (needs.size() != 2)
        return;
    KillValues const values(needs);
    Check(Near(values.Of(FieldKind::Creature, FIRST_WIDE + KINDS), 0.05 * needs[1].worthPerCredit) &&
              Near(values.Of(FieldKind::Creature, FIRST_WIDE + 1), 0.05 * needs[1].worthPerCredit) &&
              values.Of(FieldKind::Creature, FIRST_NARROW + KINDS) == 0.0f,
          "wide needs: a wide need's kinds have a value, spawned or not; a kind under the floor has none");
}

// QS25b (QS.25): grind's order of two kinds. Invariant: of the targets grind may take, it picks the nearest one whose
// kind has a value when there is one, else the nearest; the value's size does not count. Generated lists, then by hand
struct GrindTarget
{
    std::uint32_t entry;
    float distance;
};

// Grind's loop (GrindTargetValue::FindTargetForGrinding) over the candidates: the index of the pick, -1 for none
int GrindPick(KillValues const& values, std::vector<GrindTarget> const& targets)
{
    int best = -1;
    bool bestValued = false;
    for (std::size_t i = 0; i < targets.size(); ++i)
    {
        bool const valued = values.Of(FieldKind::Creature, targets[i].entry) > 0.0f;
        if (best >= 0 && !GrindBefore(valued, targets[i].distance, bestValued, targets[best].distance))
            continue;
        best = static_cast<int>(i);
        bestValued = valued;
    }
    return best;
}

Need GrindNeed(std::uint32_t entry, float chance, float worth)
{
    Need need;
    need.quest = 80;
    need.objective = 0;
    need.kind = NeedKind::Loot;
    need.left = 1;
    need.sources = {{FieldKind::Creature, entry, chance}};
    need.worthPerCredit = worth;
    return need;
}

void GrindOrder(std::uint32_t seed)
{
    constexpr std::uint32_t FIRST = 3000;
    constexpr std::uint32_t KINDS = 6;
    constexpr int LISTS = 2000;
    Gen gen{std::mt19937(seed + 2)};
    int wrong = 0;
    for (int list = 0; list < LISTS; ++list)
    {
        std::vector<Need> needs;
        for (std::uint32_t kind = 0; kind < KINDS; ++kind)
            if (gen.Chance(0.3f))
                needs.push_back(GrindNeed(FIRST + kind, gen.Real(0.01f, 1.0f), gen.Real(1.0f, 50.0f)));
        KillValues const values(needs);
        std::vector<GrindTarget> targets(static_cast<std::size_t>(gen.Int(0, 8)));
        for (GrindTarget& target : targets)
            target = {gen.Pick(FIRST, KINDS), gen.Real(0.0f, 100.0f)};
        int expected = -1;
        for (int valuedPass = 1; valuedPass >= 0 && expected < 0; --valuedPass)
            for (std::size_t i = 0; i < targets.size(); ++i)
                if ((values.Of(FieldKind::Creature, targets[i].entry) > 0.0f || !valuedPass) &&
                    (expected < 0 || targets[i].distance < targets[expected].distance))
                    expected = static_cast<int>(i);
        if (GrindPick(values, targets) != expected)
            ++wrong;
    }
    Check(!wrong, "grind order: generated lists pick the nearest kind with a value, else the nearest (" +
                      std::to_string(wrong) + " of " + std::to_string(LISTS) + " wrong)");

    constexpr std::uint32_t BOAR = 3101;    // drops the quest's item, at 5 %
    constexpr std::uint32_t BEAR = 3102;    // at 60 %
    constexpr std::uint32_t WOLF = 3103;    // worth nothing to the quests
    constexpr std::uint32_t SPIDER = 3104;  // worth nothing either
    KillValues const values(std::vector<Need>{GrindNeed(BOAR, 0.05f, 10.0f), GrindNeed(BEAR, 0.6f, 10.0f)});
    std::vector<GrindTarget> const twoKinds = {{WOLF, 8.0f}, {BOAR, 35.0f}};
    Check(GrindPick(values, twoKinds) == 1, "grind order: a kind with a value goes before a nearer one with none");
    std::vector<GrindTarget> const valuedTwice = {{WOLF, 5.0f}, {BEAR, 40.0f}, {BOAR, 20.0f}};
    Check(GrindPick(values, valuedTwice) == 2,
          "grind order: of two kinds with a value the nearer, though the farther is worth more");
    std::vector<GrindTarget> const plain = {{WOLF, 30.0f}, {SPIDER, 12.0f}};
    Check(GrindPick(values, plain) == 1 && GrindPick(KillValues(), twoKinds) == 0,
          "grind order: with no kind worth anything, or no values, the nearest");
}
}  // namespace

// Questing-3 QT45 (QT.35, QT.36): a bot's taste for a zone is fixed for its guid and the zone; over 10,000 bots its
// mean is 1, it stays within the limits and its spread grows with curiosity; no zone and every taste at 1 give 1
void TasteOfZone()
{
    using namespace FarTaste;
    constexpr std::uint32_t ZONE = 12;
    constexpr std::uint32_t BOTS = 10000;
    Numbers const numbers = FIRST_NUMBERS;
    Bot const bot{.guid = 4711};
    Check(Taste(bot, ZONE, numbers) == Taste(bot, ZONE, numbers) &&
              Taste(bot, ZONE, numbers) != Taste(bot, ZONE + 2, numbers) &&
              Taste(bot, ZONE, numbers) != Taste(Bot{.guid = 4712}, ZONE, numbers),
          "taste: fixed for a bot and a zone, another for another zone or another bot");
    Check(Taste(bot, 0, numbers) == 1.0f && Taste(bot, ZONE, Flat(numbers)) == 1.0f,
          "taste: no zone, or every taste at 1, gives 1");
    struct Spread
    {
        double mean{0.0};
        double deviation{0.0};
        float low{2.0f};
        float high{0.0f};
    };
    auto const spreadOf = [&](float curiosity)
    {
        Spread spread;
        double sum = 0.0;
        double squares = 0.0;
        for (std::uint32_t guid = 1; guid <= BOTS; ++guid)
        {
            float const taste = Taste(Bot{.guid = guid, .curiosity = curiosity}, ZONE, numbers);
            sum += taste;
            squares += static_cast<double>(taste) * taste;
            spread.low = std::min(spread.low, taste);
            spread.high = std::max(spread.high, taste);
        }
        spread.mean = sum / BOTS;
        spread.deviation = std::sqrt(std::max(0.0, squares / BOTS - spread.mean * spread.mean));
        return spread;
    };
    Spread const least = spreadOf(-1.0f);
    Spread const neutral = spreadOf(0.0f);
    Spread const most = spreadOf(1.0f);
    std::printf(
        "taste over %u bots: deviation %.3f / %.3f / %.3f (least curious / neutral / most), means %.4f / %.4f "
        "/ %.4f, most curious %.2f to %.2f\n",
        BOTS, least.deviation, neutral.deviation, most.deviation, least.mean, neutral.mean, most.mean, most.low,
        most.high);
    Check(
        std::fabs(least.mean - 1.0) < 0.01 && std::fabs(neutral.mean - 1.0) < 0.01 && std::fabs(most.mean - 1.0) < 0.01,
        "taste: its mean over 10,000 bots is 1");
    Check(least.low >= 0.5f && neutral.low >= 0.5f && most.low == 0.5f && least.high <= 1.5f && neutral.high <= 1.5f &&
              most.high == 1.5f,
          "taste: within 0.5 and 1.5, which the most curious bots reach");
    Check(least.deviation > 0.095 && least.deviation < 0.105 && neutral.deviation > 0.19 && neutral.deviation < 0.21 &&
              most.deviation > 0.26 && most.deviation < 0.3,
          "taste: deviation 0.1 for the least curious bot, 0.2 for a neutral one, 0.3 cut by the limits for the most");
}

// Questing-3 QT45 (QT.35): the taste is one factor on a quest's worth by the zone of its giver, in every part; no
// taste and every taste at 1 leave every price of today
void TasteInPrices()
{
    constexpr std::uint32_t MOB = 330;
    auto const quest = [](std::uint32_t id, std::uint32_t xp, std::vector<std::uint32_t> givers)
    {
        QuestRecord record = MakeQuest(id, xp, {MakeObjective(ObjectiveKind::Kill, MOB, 6, 0)});
        record.copperReward = 150;
        record.givers = std::move(givers);
        return record;
    };
    // 90 given in zone 12, 91 in zone 14 (its first giver's zone unknown), 92 by no spawn
    QuestIndex index = FixedIndex({quest(90, 400, {0}), quest(91, 700, {2, 1}), quest(92, 300, {})}, SourceGather{});
    index.places.resize(3);
    index.places[0].zoneId = 12;
    index.places[1].zoneId = 14;
    Pricing plain{};
    plain.level = 10;
    plain.weights.copper = 0.5f;
    FarTaste::Numbers const numbers = FarTaste::FIRST_NUMBERS;
    FarTaste::Numbers const flatNumbers = FarTaste::Flat(numbers);
    bool flatSame = true;
    bool tasted = true;
    bool parts = true;
    for (std::uint32_t guid = 1; guid <= 50; ++guid)
    {
        FarTaste::Bot const bot{.guid = guid, .curiosity = 0.4f};
        Pricing flat = plain;
        flat.taste = &flatNumbers;
        flat.tasteBot = bot;
        Pricing pricing = plain;
        pricing.taste = &numbers;
        pricing.tasteBot = bot;
        for (QuestRecord const& record : index.quests)
        {
            float const today = QuestWorth(record, plain, index);
            std::uint32_t const zone = record.id == 90 ? 12 : record.id == 91 ? 14 : 0;
            float const taste = FarTaste::Taste(bot, zone, numbers);
            std::array<QuestSlot, 1> const held = {QuestSlot{record.id, 0, {}}};
            auto const pull = [&index, &held](Pricing const& with)
            {
                std::vector<Need> const needs = Needs(index, held, 0, with, ALONE);
                return needs.empty() ? 0.0f : needs[0].worthPerCredit;
            };
            float const before = pull(plain);
            flatSame = flatSame && QuestWorth(record, flat, index) == today && pull(flat) == before;
            tasted = tasted && GiverZone(record, index) == zone &&
                     Near(QuestWorth(record, pricing, index), today * taste) && Near(pull(pricing), before * taste);
            parts = parts && QuestParts(record, pricing, index).Sum() == QuestWorth(record, pricing, index);
        }
    }
    Check(flatSame, "taste in prices: every taste at 1 leaves every price of today");
    Check(tasted,
          "taste in prices: a quest's worth and its credits' counts are today's times the taste for its giver's zone; "
          "no giver's zone, today's");
    Check(parts, "taste in prices: the parts carry the taste, so they sum to the worth");
}

// Questing-3 QT45 (PLAN 3.2 point 10): a zone's content is the worth, by colour and taste, of the quests the bot may
// take with a giver there and of the needs it holds there
void ZoneContent()
{
    constexpr std::uint32_t MOB = 340;
    auto const quest = [](std::uint32_t id, std::int32_t level, std::uint32_t giver)
    {
        QuestRecord record = MakeQuest(id, static_cast<std::uint32_t>(Take::LevelXp(level)),
                                       {MakeObjective(ObjectiveKind::Kill, MOB, 6, 0)});
        record.level = level;
        record.givers = {giver};
        return record;
    };
    // 93 and 94 (orange) in zone 12, 95 in zone 14, 96 in zone 12 but not in the game's answer, 97 at an unknown zone
    QuestIndex index = FixedIndex(
        {quest(93, 10, 0), quest(94, 13, 0), quest(95, 10, 1), quest(96, 10, 0), quest(97, 10, 2)}, SourceGather{});
    index.places.resize(3);
    index.places[0].zoneId = 12;
    index.places[1].zoneId = 14;
    std::vector<std::uint32_t> const takeable = {97, 95, 94, 93};
    Take::Facts facts;
    facts.race = HUMAN;
    facts.level = 10;
    facts.takeable = takeable;
    FarTaste::Numbers const numbers = FarTaste::FIRST_NUMBERS;
    Pricing pricing{};
    pricing.level = 10;
    pricing.taste = &numbers;
    pricing.tasteBot = FarTaste::Bot{.guid = 77};
    std::vector<ZoneWorth> const held = {{14, 50.0f}, {20, 30.0f}, {0, 99.0f}};
    std::vector<ZoneWorth> const contents = ZoneContents(index, facts, pricing, held);
    auto const worth = [&](std::uint32_t id) { return QuestWorth(*index.Find(id), pricing, index); };
    Check(contents.size() == 3 && contents[0].zone == 12 && contents[1].zone == 14 && contents[2].zone == 20,
          "zone content: one entry per zone ascending; no zone and an unknown one are none");
    Check(Near(ContentOf(contents, 12), worth(93) + worth(94)) && Near(ContentOf(contents, 14), worth(95) + 50.0) &&
              Near(ContentOf(contents, 20), 30.0) && ContentOf(contents, 13) == 0.0f,
          "zone content: the takeable quests' worth by colour and taste and the held needs' worth, by zone");
    Check(worth(94) < worth(93) && worth(93) != Take::LevelXp(10),
          "zone content: an orange quest counts less, the taste is in the worth");

    // A giver the bot's side cannot use (hostile to it, or in another phase) gives it nothing: 98's only giver in zone
    // 16 is hostile to the Alliance, 99's first giver too but its second (zone 14) is usable, 100's only giver is in
    // another phase. A Horde bot may use 98's giver
    QuestRecord twoGivers = quest(99, 10, 3);
    twoGivers.givers = {3, 1};
    QuestIndex sided = FixedIndex({quest(93, 10, 0), quest(98, 10, 3), twoGivers, quest(100, 10, 4)}, SourceGather{});
    sided.places.resize(5);
    sided.places[0].zoneId = 12;
    sided.places[1].zoneId = 14;
    sided.places[3].zoneId = 16;
    sided.places[3].hostileTo = 1u << 0;
    sided.places[4].zoneId = 18;
    sided.places[4].otherPhase = true;
    std::vector<std::uint32_t> const sidedTakeable = {93, 98, 99, 100};
    Take::Facts sidedFacts = facts;
    sidedFacts.takeable = sidedTakeable;
    std::vector<ZoneWorth> const alliance = ZoneContents(sided, sidedFacts, pricing);
    auto const sidedWorth = [&](std::uint32_t id) { return QuestWorth(*sided.Find(id), pricing, sided); };
    Check(alliance.size() == 2 && Near(ContentOf(alliance, 12), sidedWorth(93)) &&
              Near(ContentOf(alliance, 14), sidedWorth(99)) && ContentOf(alliance, 16) == 0.0f &&
              ContentOf(alliance, 18) == 0.0f,
          "zone content: only givers the bot's side can use count, in the zone of the usable giver");
    sidedFacts.race = ORC;
    std::vector<ZoneWorth> const horde = ZoneContents(sided, sidedFacts, pricing);
    Check(ContentOf(horde, 16) > 0.0f && ContentOf(horde, 18) == 0.0f,
          "zone content: a giver hostile to the other side counts for this one");
}

// LT1a2 (the user, 2026-12-10): below 10 a bot takes quests only at givers in its race's start zone. Givers in Elwynn
// Forest (12) and Stormwind City (1519): at 1 and 9 a human's takes are Elwynn's and the class quest's in Stormwind; a
// held quest's hand-in in Stormwind stays; a giver template the quest also names in Stormwind gives nothing; at 10
// every take counts. A human at 3 in Stormwind with nothing held finds its takes, near or far, only in Elwynn.
// questing-4 QU6 (QU.5): a giver in another race's start zone (Azuremyst Isle, 3524) gives nothing at any level; a
// draenei takes there and not in Elwynn. A class quest there is refused when the race has a version elsewhere (126, its
// exclusive group's 127 in Elwynn) or QU5 narrowed it to others (129), and taken when it has none (128)
void FirstZoneTakes()
{
    constexpr std::uint32_t ELWYNN = 12;
    constexpr std::uint32_t STORMWIND = 1519;
    constexpr std::uint32_t HOME_GIVER = 760;
    constexpr std::uint32_t CITY_GIVER = 761;
    constexpr std::uint32_t TRAINER = 762;
    constexpr std::uint32_t CITY_ENDER = 763;
    constexpr std::uint32_t BOTH_GIVER = 764;
    constexpr std::uint32_t ISLE_GIVER = 765;
    constexpr std::uint32_t AZUREMYST = 3524;
    constexpr std::uint8_t DRAENEI = 11;
    constexpr std::uint32_t WARRIOR = 1;
    auto const place = [](std::uint32_t entry, std::uint32_t zone, float x)
    {
        QuestPlace at;
        at.mapId = MAP_A;
        at.x = x;
        at.y = Mid(0);
        at.entry = entry;
        at.zoneId = zone;
        return at;
    };
    auto const build = [&](std::uint8_t level)
    {
        auto const quest = [level](std::uint32_t id, std::vector<std::uint32_t> givers)
        {
            QuestRecord record = MakeQuest(id, static_cast<std::uint32_t>(Take::LevelXp(level)), {});
            record.level = level;
            record.givers = std::move(givers);
            return record;
        };
        QuestRecord classQuest = quest(122, {2});
        classQuest.classMask = 1u << (WARRIOR - 1);
        QuestRecord held = quest(123, {0});
        held.enders = {3};
        QuestRecord isleClass = quest(126, {6});
        isleClass.classMask = classQuest.classMask;
        isleClass.exclusiveGroup = 126;
        QuestRecord homeClass = quest(127, {0});
        homeClass.classMask = classQuest.classMask;
        homeClass.exclusiveGroup = 126;
        QuestRecord onlyClass = quest(128, {6});
        onlyClass.classMask = classQuest.classMask;
        QuestRecord narrowedClass = quest(129, {6});
        narrowedClass.classMask = classQuest.classMask;
        narrowedClass.raceMask = 1u << (DRAENEI - 1);
        QuestRecord crumbClass = quest(130, {6});
        crumbClass.classMask = classQuest.classMask;
        crumbClass.breadcrumbFor = 127;
        QuestRecord holiday = quest(131, {6});
        holiday.holidayRuns = true;
        QuestIndex index =
            FixedIndex({quest(120, {0}), quest(121, {1}), classQuest, held, quest(124, {4, 5}), quest(125, {6}),
                        isleClass, homeClass, onlyClass, narrowedClass, crumbClass, holiday},
                       SourceGather{});
        index.places = {place(HOME_GIVER, ELWYNN, Mid(0)),   place(CITY_GIVER, STORMWIND, Mid(9)),
                        place(TRAINER, STORMWIND, Mid(9)),   place(CITY_ENDER, STORMWIND, Mid(9)),
                        place(BOTH_GIVER, ELWYNN, Mid(1)),   place(BOTH_GIVER, STORMWIND, Mid(9)),
                        place(ISLE_GIVER, AZUREMYST, Mid(2))};
        ClassQuests::MarkAbroad(index);
        return index;
    };
    std::vector<std::uint32_t> takeable = {120, 121, 122, 124, 125, 126, 127, 128, 129};
    std::array<std::uint32_t, 1> const inLog = {123};
    std::vector<std::uint32_t> candidates = {120, 121, 122, 123, 124, 125, 126, 127, 128, 129};
    auto const takes =
        [&](std::uint8_t level, std::optional<std::uint32_t> mapId, bool holds, std::uint8_t race = HUMAN)
    {
        QuestIndex const index = build(level);
        Take::Facts facts;
        facts.race = race;
        facts.level = level;
        if (holds)
            facts.inLog = inLog;
        facts.takeable = takeable;
        std::string ids;
        for (Need const& need : TakeNeeds(index, facts, mapId, candidates, Pricing{}))
            ids += std::to_string(need.quest) + ":" + std::to_string(need.sources.size()) + ":" +
                   std::to_string(need.sources.empty() ? 0u : need.sources[0].entry) + " ";
        return ids;
    };
    std::string const one = takes(1, MAP_A, true);
    std::string const nine = takes(9, MAP_A, true);
    std::string const ten = takes(10, MAP_A, true);
    std::string const home = "120:1:760 122:1:762 127:1:760 128:1:765 ";
    Check(one == home && nine == home,
          "first zone takes (LT1a2): at 1 and 9 a human takes only at its Elwynn giver and the class quest's in "
          "Stormwind; a giver it shares with Stormwind none (" +
              one + "| " + nine + ")");
    Check(ten == "120:1:760 121:1:761 122:1:762 124:1:764 127:1:760 128:1:765 ",
          "first zone takes (LT1a2): at 10 every take counts (" + ten + ")");

    std::string const human = takes(12, MAP_A, true);
    std::string const draenei = takes(12, MAP_A, true, DRAENEI);
    Check(human == ten && draenei == "121:1:761 122:1:762 125:1:765 126:1:765 128:1:765 129:1:765 ",
          "foreign start zone takes (QU6): at 12 a human takes from the Azuremyst giver only the class quest it has "
          "no version of elsewhere; a draenei takes there and not in Elwynn (" +
              human + "| " + draenei + ")");

    candidates.push_back(131);
    takeable.push_back(131);
    std::string const guest = takes(10, MAP_A, true);
    std::string const child = takes(9, MAP_A, true);
    std::string const foe = takes(12, MAP_A, true, ORC);
    Check(
        guest == ten + "131:1:765 " && child == home && foe.find("131:") == std::string::npos,
        "foreign start zone takes (WHE.21): from 10 a human takes a running holiday's quest from the Azuremyst giver, "
        "at 9 not, an orc never (" +
            guest + "| " + child + "| " + foe + ")");

    QuestIndex const marks = build(12);
    Check(marks.Find(128)->abroadRaces && !marks.Find(130)->abroadRaces,
          "foreign start zone takes (QU6): a class breadcrumb is no step and is never taken abroad");

    QuestIndex const nineIndex = build(9);
    std::vector<QuestSlot> const log = {{123, QuestPlan::SLOT_COMPLETE, {}}};
    std::vector<Need> const handIn = Needs(nineIndex, log, 0, Pricing{}, ALONE);
    Check(handIn.size() == 1 && handIn[0].kind == NeedKind::HandIn && handIn[0].sources.size() == 1 &&
              handIn[0].sources[0].entry == CITY_ENDER,
          "first zone takes (LT1a2): a held quest's hand-in at its ender in Stormwind stays at 9");

    std::string const near = takes(3, MAP_A, false);
    std::string const far = takes(3, std::nullopt, false);
    Check(near == home && far == home,
          "first zone takes (LT1a2): a human at 3 in Stormwind with nothing held takes, on its map or on every map, "
          "only in Elwynn and the class quest (" +
              near + "| " + far + ")");

    using FarTaste::TakesIn;
    bool const table =
        FarTaste::StartZoneOf(HUMAN) == ELWYNN && FarTaste::StartZoneOf(ORC) == 14 && FarTaste::StartZoneOf(0) == 0 &&
        TakesIn(ELWYNN, HUMAN, 1, false) && !TakesIn(STORMWIND, HUMAN, 9, false) &&
        TakesIn(STORMWIND, HUMAN, 9, true) && TakesIn(STORMWIND, HUMAN, 10, false) &&
        TakesIn(STORMWIND, HUMAN, 0, false) && TakesIn(STORMWIND, 0, 3, false) && !TakesIn(ELWYNN, ORC, 5, false) &&
        TakesIn(14, ORC, 5, false) && !TakesIn(0, HUMAN, 5, false) && !TakesIn(AZUREMYST, HUMAN, 12, false) &&
        !TakesIn(AZUREMYST, HUMAN, 80, true) && !TakesIn(AZUREMYST, HUMAN, 0, false) &&
        TakesIn(AZUREMYST, DRAENEI, 12, false) && TakesIn(AZUREMYST, 0, 12, false) &&
        TakesIn(AZUREMYST, HUMAN, 12, true, true) && !TakesIn(STORMWIND, HUMAN, 9, false, false) &&
        TakesIn(AZUREMYST, HUMAN, 10, false, false, true) && !TakesIn(AZUREMYST, HUMAN, 9, false, false, true) &&
        !TakesIn(STORMWIND, HUMAN, 9, false, false, true) && !TakesIn(AZUREMYST, ORC, 80, false, false, true) &&
        TakesIn(215, ORC, 10, false, false, true) && !TakesIn(ELWYNN, 10, 80, false, false, true);
    Check(table,
          "first zone takes (LT1a2, QU6): the start zone table, class quests, level 0 and a race without a start "
          "zone unbound, an unknown giver zone outside, another race's start zone refused at every level");
}

// Questing-3 QT45 (PLAN 3.2 points 10 and 11, QT.36): a move's worth per minute is the far route's rate times
// T / (T + trip), T the minutes the zone's content lasts at it up to 4 hours; curiosity counts the trip between in
// full and by half, an unseen zone up to 30 % more for a curious bot; an explorer counts no trip and a zone up to 30 %
// more the farther it is
void MoveRules()
{
    using namespace FarTaste;
    Numbers const numbers = FIRST_NUMBERS;
    Bot const least{.guid = 1, .curiosity = -1.0f};
    Bot const neutral{.guid = 1};
    Bot const most{.guid = 1, .curiosity = 1.0f};
    Bot const explorer{.guid = 1, .curiosity = -1.0f, .explorer = true};
    auto const per = [&](float trip, float content, Bot const& bot, bool unseen = false)
    {
        return WorthOfMove(Move{.rate = 2.0f, .content = content, .tripMinutes = trip, .unseen = unseen}, bot, numbers);
    };
    // content 360: three hours at the rate 2
    Check(std::fabs(per(10.0f, 360.0f, least).perMinute - 0.95f * 2.0f) < 0.01f &&
              std::fabs(per(30.0f, 360.0f, least).perMinute - 0.86f * 2.0f) < 0.01f &&
              Near(per(60.0f, 360.0f, least).perMinute, 0.75 * 2.0) && Near(per(0.0f, 360.0f, least).perMinute, 2.0),
          "move: three hours of content, the whole trip counted: trip 10 / 30 / 60 min gives 0.95 / 0.86 / 0.75 of the "
          "rate; no trip, the rate");
    MoveWorth const capped = per(60.0f, 2000.0f, least);
    Check(Near(capped.contentMinutes, 240.0) && Near(capped.perMinute, 2.0 * 240.0 / 300.0),
          "move: the content is counted up to 4 hours");
    Check(Near(per(60.0f, 360.0f, most).perMinute, 2.0 * 180.0 / 210.0) &&
              Near(per(60.0f, 360.0f, neutral).perMinute, 2.0 * 180.0 / 225.0) &&
              Near(per(60.0f, 360.0f, most).countedTrip, 30.0) && Near(TripShare(neutral, numbers), 0.75),
          "move: the most curious bot counts half the trip, a neutral one three quarters");
    Check(
        Near(per(60.0f, 360.0f, most, true).perMinute, 1.3 * 2.0 * 180.0 / 210.0) &&
            Near(per(60.0f, 360.0f, least, true).perMinute, 2.0 * 180.0 / 240.0) &&
            Near(per(60.0f, 360.0f, neutral, true).perMinute, 2.0 * 180.0 / 225.0),
        "move: an unseen zone counts 30 % more for the most curious bot, nothing more for a neutral or incurious one");
    Check(Near(per(0.0f, 360.0f, explorer).explorer, 1.0) && Near(per(30.0f, 360.0f, explorer).explorer, 1.15) &&
              Near(per(60.0f, 360.0f, explorer).explorer, 1.3) && Near(per(120.0f, 360.0f, explorer).explorer, 1.3) &&
              per(120.0f, 360.0f, explorer).countedTrip == 0.0f && per(60.0f, 360.0f, most).explorer == 1.0f,
          "move: an explorer counts no trip, and a zone up to 30 % more, in full from an hour's trip");
    Check(Near(per(0.0f, 360.0f, explorer).perMinute, 2.0) && Near(per(60.0f, 360.0f, explorer).perMinute, 2.0) &&
              Near(per(120.0f, 360.0f, explorer).perMinute, 2.0),
          "move (QT5a, QT.46 b): the explorer's factor picks where to go, it is not in the worth against the stay "
          "(mutant: perMinute times the explorer factor)");
    Check(per(30.0f, 0.0f, most).perMinute == 0.0f &&
              WorthOfMove(Move{.content = 360.0f, .tripMinutes = 30.0f}, most, numbers).perMinute == 0.0f,
          "move: no content or no rate, no worth");
    MoveWorth const parts = per(45.0f, 300.0f, most, true);
    Check(parts.countedTrip == CountedTrip(45.0f, most, numbers) &&
              parts.zoneFactor == ZoneFactor(0, 45.0f, true, most, numbers) &&
              Near(parts.plainPerMinute * parts.zoneFactor, parts.perMinute) && parts.plainPerMinute < parts.perMinute,
          "move: its counted trip and zone factor are the rules a far place's choice can read; its worth without the "
          "zone's factors times them is its worth");
    Check(Near(RateOf(60.0f, 40.0f, 10.0f), 2.0) && RateOf(10.0f, 10.0f, 10.0f) == 0.0f,
          "move: the rate is the far route's worth over its minutes after the trip");
    TraitRules::BotTraits traits;
    traits.Values[TraitRules::Index(TraitRules::Trait::Curiosity)] = TraitRules::MAX_VALUE / 2;
    traits.Interests[1] = static_cast<std::uint8_t>(TraitRules::Interest::Exploring) + 1;
    Bot const rolled = BotOf((std::uint64_t{1} << 40) | 321, traits);
    Bot const plain = BotOf(321, std::nullopt);
    Check(rolled.guid == 321 && Near(rolled.curiosity, 0.5) && rolled.explorer && plain.guid == 321 &&
              plain.curiosity == 0.0f && !plain.explorer,
          "move: the bot's curiosity and interest Exploring from its traits; without traits neutral");
}

// Questing-3 QT45c (QT.40): a zone tied to the bot's race counts 50 / 35 / 20 % more by its tier or its row's own
// strength, in full through the zone's level band (the user, 2026-12-14), then less in a line to nothing 10 levels
// above the band's top; a zone's content offset (a race-free row, 2026-12-14) applies to every race on top; another
// race's zone without an offset, a zone without a row and numbers without the bias give 1; the bias is one of the
// zone's factors
void RaceBiasRules()
{
    using namespace FarTaste;
    constexpr std::uint8_t HUMAN = 1, ORC = 2, DWARF = 3, NIGHT_ELF = 4, UNDEAD = 5, GNOME = 7, TROLL = 8;
    constexpr std::uint32_t LOCH_MODAN = 38, WESTFALL = 40, BARRENS = 17, SILVERPINE = 130, ASHENVALE = 331;
    constexpr std::uint32_t DUSKWOOD = 10, STRANGLETHORN = 33, ELWYNN = 12, DARKSHORE = 148;
    Numbers const numbers = FIRST_NUMBERS;
    constexpr std::uint8_t DRAENEI = 11;
    Check(
        Near(ZoneBias(LOCH_MODAN, DWARF, 5, numbers), 1.25 * 5.0) &&
            Near(ZoneBias(LOCH_MODAN, GNOME, 10, numbers), 1.25 * 5.0) &&
            Near(ZoneBias(WESTFALL, HUMAN, 5, numbers), 1.15 * 2.0) &&
            Near(ZoneBias(DARKSHORE, NIGHT_ELF, 10, numbers), 0.8 * 2.5),
        "race bias: Loch Modan +25 % content offset times +400 % for dwarves and gnomes (QT.41, the user 2026-12-14); "
        "Westfall +15 % times +100 % for humans, Darkshore -20 % times +150 % for night elves");
    Check(Near(ZoneBias(DARKSHORE, DRAENEI, 10, numbers), 0.8 * 1.5) &&
              Near(ZoneBias(BARRENS, ORC, 5, numbers), 0.9 * 1.5),
          "race bias: a tier 1 row without its own strength keeps the tier's 50 %, times the zone's content offset");
    Check(Near(ZoneBias(DUSKWOOD, HUMAN, 12, numbers), 1.35) && Near(ZoneBias(STRANGLETHORN, TROLL, 12, numbers), 1.2),
          "race bias: Duskwood is tier 2 for humans (35 %), Stranglethorn Vale tier 3 for trolls (20 %)");
    Check(!TieOf(LOCH_MODAN, ORC) && !TieOf(BARRENS, DWARF) && Near(ZoneBias(LOCH_MODAN, ORC, 5, numbers), 1.25) &&
              ZoneBias(SILVERPINE, HUMAN, 5, numbers) == 1.0f && Near(ZoneBias(WESTFALL, UNDEAD, 5, numbers), 1.15) &&
              Near(ZoneBias(ASHENVALE, NIGHT_ELF, 5, numbers), 1.35) &&
              Near(ZoneBias(ASHENVALE, ORC, 5, numbers), 1.35) && ZoneBias(ASHENVALE, HUMAN, 5, numbers) == 1.0f,
          "race bias: no Alliance race gets a Horde race's zone or the other way (only the zone's content offset); a "
          "zone of both sides, each its own");
    Check(ZoneBias(ELWYNN, HUMAN, 5, numbers) == 1.0f && Near(ZoneBias(LOCH_MODAN, 0, 5, numbers), 1.25) &&
              ZoneBias(0, DWARF, 5, numbers) == 1.0f,
          "race bias: a zone without a row 1, a bot without a race the content offset only, no zone 1");
    // Westfall's and Loch Modan's band 10-20: full to 20, half at 25, none from 30
    Check(Near(ZoneBias(WESTFALL, HUMAN, 10, numbers), 2.3) && Near(ZoneBias(WESTFALL, HUMAN, 20, numbers), 2.3) &&
              Near(ZoneBias(WESTFALL, HUMAN, 25, numbers), 1.075 * 1.5) &&
              ZoneBias(WESTFALL, HUMAN, 30, numbers) == 1.0f && Near(ZoneBias(LOCH_MODAN, DWARF, 15, numbers), 6.25) &&
              Near(ZoneBias(LOCH_MODAN, DWARF, 20, numbers), 6.25) &&
              Near(ZoneBias(LOCH_MODAN, DWARF, 25, numbers), 1.125 * 3.0) &&
              ZoneBias(LOCH_MODAN, DWARF, 30, numbers) == 1.0f && ZoneBias(LOCH_MODAN, DWARF, 60, numbers) == 1.0f,
          "race bias fades: full through the band (20), falling in a line (25: half), none 10 levels above its top");
    bool falling = true;
    for (std::uint8_t level = 2; level <= 80; ++level)
        falling = falling && ZoneBias(STRANGLETHORN, TROLL, level, numbers) <=
                                 ZoneBias(STRANGLETHORN, TROLL, static_cast<std::uint8_t>(level - 1), numbers);
    Check(falling && Near(ZoneBias(STRANGLETHORN, TROLL, 30, numbers), 1.2) &&
              ZoneBias(STRANGLETHORN, TROLL, 55, numbers) == 1.0f,
          "race bias fades: never rises with the level (Stranglethorn Vale, band 30-45: full to 45, none at 55)");
    Numbers doubled = numbers;
    for (float& bias : doubled.raceBias)
        bias *= 2.0f;
    doubled.raceFadeLevels = 20.0f;
    doubled.raceZoneScale = 2.0f;
    Check(Near(ZoneBias(WESTFALL, HUMAN, 5, doubled), 1.3 * 3.0) &&
              Near(ZoneBias(WESTFALL, HUMAN, 25, doubled), 1.225 * 2.5) &&
              Near(ZoneBias(DUSKWOOD, HUMAN, 5, doubled), 1.7),
          "race bias: each number is the numbers' (doubled: the rows' own strengths and the tiers twice as much; fade "
          "over 20 levels)");
    Numbers halved = numbers;
    halved.raceZoneScale = 0.5f;
    for (float& bias : halved.raceBias)
        bias *= 0.5f;
    Check(Near(ZoneBias(LOCH_MODAN, DWARF, 5, halved), 1.125 * 3.0) &&
              Near(ZoneBias(LOCH_MODAN, DWARF, 5, doubled), 1.5 * 9.0) &&
              Near(ZoneBias(WESTFALL, HUMAN, 5, halved), 1.075 * 1.5) &&
              ZoneBias(LOCH_MODAN, DWARF, 5, NoZoneBias(numbers)) == 1.0f,
          "race bias: a row's own strength scales with the half and double arms; without the bias 1");
    bool flat = true;
    for (ZoneTie const& tie : ZONE_TIES)
        for (std::uint8_t race = 1; race <= 11; ++race)
            flat = flat && ZoneBias(tie.zone, race, 1, Flat(numbers)) == 1.0f &&
                   ZoneBias(tie.zone, race, 1, NoZoneBias(numbers)) == 1.0f;
    Check(flat, "race bias: numbers flat or without the bias give 1 for every zone and race");
    Bot const dwarf{.guid = 9, .curiosity = 1.0f, .race = DWARF, .level = 5};
    Bot const raceless{.guid = 9, .curiosity = 1.0f};
    Check(Near(ZoneFactor(LOCH_MODAN, 45.0f, true, dwarf, numbers), 1.3 * 6.25) &&
              ZoneFactor(LOCH_MODAN, 45.0f, true, dwarf, NoZoneBias(numbers)) ==
                  ZoneFactor(ELWYNN, 45.0f, true, raceless, numbers) &&
              Near(PickValue(300.0f, 20.0f, 30.0f, LOCH_MODAN, false, dwarf, numbers),
                   5.0 * PickValue(300.0f, 20.0f, 30.0f, LOCH_MODAN, false, raceless, numbers)),
          "race bias: one of the zone's factors, so in a far place's pick; without the bias today's factor");
    Move const move{.rate = 2.0f, .content = 360.0f, .tripMinutes = 30.0f, .zone = LOCH_MODAN};
    Check(Near(WorthOfMove(move, dwarf, numbers).perMinute, 5.0 * WorthOfMove(move, raceless, numbers).perMinute) &&
              WorthOfMove(move, dwarf, Flat(numbers)).perMinute == WorthOfMove(move, raceless, Flat(numbers)).perMinute,
          "race bias: in a move's worth; with flat numbers the worth is today's");
    // QT5a (QT.46 a): a move counts its destination's bias over the bias of the zone the bot stands in
    Bot const human{.guid = 9, .race = HUMAN, .level = 12};
    auto const from = [&](std::uint32_t stand, std::uint32_t to)
    {
        return WorthOfMove({.rate = 2.0f, .content = 360.0f, .tripMinutes = 30.0f, .zone = to, .standZone = stand},
                           human, numbers);
    };
    Check(Near(ZoneBias(WESTFALL, HUMAN, 12, numbers), 2.3) && Near(from(WESTFALL, DARKSHORE).zoneFactor, 0.8 / 2.3) &&
              Near(from(WESTFALL, DUSKWOOD).zoneFactor, 1.35 / 2.3) && Near(from(WESTFALL, DARKSHORE).standBias, 2.3) &&
              Near(from(ELWYNN, WESTFALL).zoneFactor, 2.3) && Near(from(ELWYNN, DARKSHORE).zoneFactor, 0.8) &&
              Near(from(0, WESTFALL).zoneFactor, 2.3) && from(0, DARKSHORE).standBias == 1.0f &&
              Near(from(WESTFALL, DARKSHORE).plainPerMinute, from(ELWYNN, DARKSHORE).plainPerMinute) &&
              Near(from(WESTFALL, DARKSHORE).perMinute * 2.3, from(ELWYNN, DARKSHORE).perMinute),
          "race bias (QT5a, QT.46 a): from Westfall a level-12 human counts Darkshore x0.8/2.3 and Duskwood x1.35/2.3; "
          "from Elwynn (no bias) and from an unknown zone as before; the worth without the zone's factors is the same "
          "(mutant: no divisor)");
    std::vector<std::uint32_t> zones;
    std::vector<std::uint32_t> offsets;
    bool rows = true;
    bool once = true;
    for (ZoneTie const& tie : ZONE_TIES)
    {
        rows = rows && tie.zone && tie.bandLow < tie.bandHigh;
        if (!tie.races)
        {
            offsets.push_back(tie.zone);
            rows = rows && !tie.tier && tie.strength != 0.0f;
            continue;
        }
        zones.push_back(tie.zone);
        rows = rows && tie.tier >= 1 && tie.tier <= 3;
        for (ZoneTie const& other : ZONE_TIES)
            once = once && (&other == &tie || other.zone != tie.zone || !(other.races & tie.races));
    }
    std::sort(zones.begin(), zones.end());
    std::sort(offsets.begin(), offsets.end());
    Check(rows && once && std::unique(zones.begin(), zones.end()) - zones.begin() == 25 &&
              std::adjacent_find(offsets.begin(), offsets.end()) == offsets.end() && offsets.size() == 7 &&
              ZONE_TIES.size() == 33,
          "race bias: 25 zones tied to races, a race in a zone once, with a tier of 1 to 3 and a level band; 7 content "
          "offsets, a zone's once, with their own strength");
    // QT45d (QT.41): the general zone bias, on a table of its own rows
    constexpr std::array<ZoneTie, 3> OWN{{{500, 0, 0, 10, 20, -0.5f},  // every race, half the factor's excess less
                                          {501, Races::ORC, 0, 10, 20, 1.0f},  // orcs only, +100 %
                                          {502, 0, 1, 10, 20}}};               // every race, tier 1
    auto const own = [&](std::uint32_t zone, std::uint8_t race, std::uint8_t level, Numbers const& n)
    { return ZoneBiasIn(OWN, zone, race, level, n); };
    Check(
        Near(own(500, DWARF, 5, numbers), 0.5) && Near(own(500, ORC, 5, numbers), 0.5) &&
            own(500, 0, 5, numbers) < 1.0f && Near(own(502, UNDEAD, 5, numbers), 1.5) &&
            Near(own(502, 0, 5, numbers), 1.5),
        "zone bias: a row without races applies to every race (also a bot without one); a negative strength lowers it");
    Check(
        Near(own(501, ORC, 5, numbers), 2.0) && own(501, DWARF, 5, numbers) == 1.0f && own(501, 0, 5, numbers) == 1.0f,
        "zone bias: a row with races applies to those only");
    Check(Near(own(500, DWARF, 15, numbers), 0.5) && Near(own(500, DWARF, 25, numbers), 0.75) &&
              own(500, DWARF, 40, numbers) == 1.0f,
          "zone bias: a race-free row fades with the level by the same rule");
    Numbers strong = numbers;
    strong.raceZoneScale = 10.0f;
    Check(own(500, DWARF, 5, strong) == ZONE_BIAS_FLOOR && own(500, DWARF, 5, NoZoneBias(numbers)) == 1.0f &&
              own(500, DWARF, 5, Flat(numbers)) == 1.0f && ZoneBiasIn(OWN, 0, DWARF, 5, numbers) == 1.0f,
          "zone bias: never below the floor (0.25); numbers flat or without the bias, and no zone, give 1");
    Bot const made = BotOf(77, std::nullopt, DWARF, 12);
    Check(made.race == DWARF && made.level == 12, "race bias: the bot's race and level come with it");
}

// Questing-4 QU34 (QU39's wording): the share of a quest's work still open, the mean over its worked objectives of the
// credits open by the credits needed
void WorkShare()
{
    QuestRecord const wolves = MakeQuest(62, 500, {MakeObjective(ObjectiveKind::Kill, 612, 8, 0)});
    QuestRecord const two = MakeQuest(
        63, 500,
        {MakeObjective(ObjectiveKind::Kill, 610, 10, 0), MakeObjective(ObjectiveKind::Item, 910, 2, POI_FIRST_ITEM)});
    QuestSlot oneLeft{62, 0, {}};
    oneLeft.counters[0] = 7;
    QuestSlot half{63, 0, {}};
    half.counters[0] = 5;
    half.items[0] = 2;
    QuestSlot const complete{62, QuestPlan::SLOT_COMPLETE, {}};
    Check(Near(WorkLeft(wolves, oneLeft), 0.125) && Near(WorkLeft(wolves, QuestSlot{62, 0, {}}), 1.0) &&
              Near(WorkLeft(two, half), 0.25) && WorkLeft(wolves, complete) == 0.0f,
          "work left: 1 of 8 kills open is 0.125, none done 1, half of one objective and the other done 0.25, a "
          "complete quest 0");
}

int main(int argc, char** argv)
{
    std::uint32_t seed = DEFAULT_SEED;
    if (argc > 1)
        seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    MomentTen();
    TwoSources();
    AttachedRule();
    Colours();
    CraftQuest();
    ChainWorth();
    UpgradeWorth();
    Kinds();
    Beat();
    OtherTalker();
    GeneratedLogs(seed);
    Steps();
    PlacesAndTakes();
    ListedAndAlone();
    GeneratedSteps(seed);
    KillWorth();
    WideNeeds();
    GrindOrder(seed);
    TasteOfZone();
    TasteInPrices();
    ZoneContent();
    FirstZoneTakes();
    MoveRules();
    RaceBiasRules();
    WorkShare();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
