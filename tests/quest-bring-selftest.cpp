/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the items whose source comes only after an act (QuestBringRules.h; questing-coverage
// `item_after_activation`): an item objective that no spawned source holds gets the act that brings one out, at the
// act's own places and for the sides that can do it; one with a spawned source stays loot or a chest, and one without
// a known act stays refused; a click goes before a kill; an act of one quest serves no other; the look seeks what came
// before the act's targets, and the planner's need names both; the wait after an act (settle, next target, again); an
// item that only vendors have is bought at the nearest ones that serve the bot's side, one with a spawned source never;
// an item made in the bags waits for each of its parts at its count, and one whose part has no place is not made.
// Build (Git Bash, module root): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Bot /I src/Mgr/Travel
// /I src/Ai/Awareness /I src/Ai/Item tests/quest-bring-selftest.cpp
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "QuestCallRules.h"
#include "QuestExecRules.h"
#include "QuestFetchRules.h"
#include "QuestFieldExec.h"
#include "QuestFields.h"
#include "QuestPlaceFixture.h"

using namespace Planner;
using namespace Planner::QuestExec;
using namespace Planner::QuestBrings;

namespace
{
constexpr std::uint32_t MAP = 0;
constexpr std::uint8_t ALLIANCE = 0;
constexpr std::uint8_t HORDE = 1;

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

// One quest per shape; its item is 1000 + the quest's number, the item's loot id the same
constexpr std::uint32_t Q_KILL = 1;      // a kill leaves a container
constexpr std::uint32_t Q_CLICK = 2;     // a click brings a creature; a kill would too
constexpr std::uint32_t Q_NEAR = 3;      // one of two spawns brings the creature
constexpr std::uint32_t Q_TRIGGER = 4;   // an area trigger brings it
constexpr std::uint32_t Q_ACCEPT = 5;    // the giver brings it at the accept
constexpr std::uint32_t Q_ITEM = 6;      // an item at the objective's point of interest
constexpr std::uint32_t Q_FOCUS = 7;     // an item at a spell focus
constexpr std::uint32_t Q_SPAWNED = 8;   // the click's creature, and a spawned one that has the item too
constexpr std::uint32_t Q_UNKNOWN = 9;   // a hidden source without an act
constexpr std::uint32_t Q_OTHER = 10;    // Q_ACCEPT's item for a quest whose giver brings nothing
constexpr std::uint32_t Q_NOPLACE = 11;  // the act's creature has no spawn
constexpr std::uint32_t Q_USED = 12;     // a creature to kill that the use of an object makes
constexpr std::uint32_t Q_CALLED = 13;   // a creature to kill that the quest's item calls
constexpr std::uint32_t HIDDEN = 5000;   // + the quest: its hidden source
constexpr std::uint32_t VIA = 6000;      // + the quest: what the act is done at
constexpr std::uint32_t FOCUS = 7000;
constexpr std::uint32_t ITEM_SET_DOWN = 8000;
constexpr std::uint32_t FOE = 8001;

std::uint32_t ItemOf(std::uint32_t quest) { return 1000 + (quest == Q_OTHER ? Q_ACCEPT : quest); }

BringFact Fact(BringHow how, std::uint32_t quest, bool sourceObject = false)
{
    BringFact fact;
    fact.how = how;
    fact.via = VIA + quest;
    fact.source = HIDDEN + quest;
    fact.sourceObject = sourceObject;
    return fact;
}

QuestGather Gather()
{
    QuestGather in;
    for (std::uint32_t id = Q_KILL; id <= Q_NOPLACE; ++id)
    {
        QuestRecord quest;
        quest.id = id;
        quest.level = 20;
        quest.minLevel = 15;
        quest.xpBase = 1000;
        quest.objectives.push_back({ObjectiveKind::Item, ItemOf(id), 1, POI_FIRST_ITEM, {}});
        in.quests.push_back(quest);
        if (id == Q_OTHER)
            continue;
        SourceKind const kind = id == Q_KILL ? SourceKind::Object : SourceKind::Corpse;
        LootRow row;
        row.lootId = row.item = ItemOf(id);
        row.chance = 100.0f;
        in.sources.tables[static_cast<std::size_t>(kind)].push_back(row);
        in.sources.owners.push_back({kind, ItemOf(id), HIDDEN + id});
    }
    auto const at = [&in](std::uint32_t entry, bool object, float x)
    { in.targets.push_back({entry, object, MAP, x, 0.0f, 10.0f}); };

    in.brings.push_back(Fact(BringHow::Kill, Q_KILL, true));
    in.brings.back().friendlyTo = 1u << HORDE;
    at(VIA + Q_KILL, false, 100.0f);

    BringFact kill = Fact(BringHow::Kill, Q_CLICK);
    kill.via = VIA + Q_KILL;
    in.brings.push_back(kill);
    in.brings.push_back(Fact(BringHow::Object, Q_CLICK));
    at(VIA + Q_CLICK, true, 200.0f);

    in.brings.push_back(Fact(BringHow::Near, Q_NEAR));
    in.brings.back().x = 3000.0f;
    in.brings.back().radius = 100.0f;
    at(VIA + Q_NEAR, false, 300.0f);
    at(VIA + Q_NEAR, false, 3010.0f);

    in.brings.push_back(Fact(BringHow::Trigger, Q_TRIGGER));
    in.brings.back().x = 400.0f;
    in.brings.back().radius = 15.0f;

    in.brings.push_back(Fact(BringHow::Accept, Q_ACCEPT));
    in.brings.back().quest = Q_ACCEPT;
    at(VIA + Q_ACCEPT, false, 500.0f);

    for (std::uint32_t const id : {Q_ITEM, Q_FOCUS})
    {
        in.brings.push_back(Fact(BringHow::Item, id));
        in.brings.back().quest = id;
        PoiInput poi{id, POI_FIRST_ITEM, MAP, {{600.0f, 0.0f}}, {12.0f}, 1};
        in.pois.push_back(poi);
    }
    UseSpell focus;
    focus.spellId = 77;
    focus.focusId = 5;
    focus.focusYards = 6.0f;
    focus.focusObjects = {FOCUS};
    in.uses.spells.push_back(focus);
    in.uses.items.push_back({Q_FOCUS, VIA + Q_FOCUS, 77, {}});
    at(FOCUS, true, 700.0f);

    in.brings.push_back(Fact(BringHow::Object, Q_SPAWNED));
    at(VIA + Q_SPAWNED, true, 800.0f);
    in.sources.owners.push_back({SourceKind::Corpse, ItemOf(Q_SPAWNED), HIDDEN});
    in.sources.spawns.push_back({HIDDEN, false, MAP, 850.0f, 0.0f, 10.0f});

    in.brings.push_back(Fact(BringHow::Kill, Q_NOPLACE));

    for (std::uint32_t const id : {Q_USED, Q_CALLED})
    {
        QuestRecord quest;
        quest.id = id;
        quest.level = 20;
        quest.minLevel = 15;
        quest.xpBase = 1000;
        quest.objectives.push_back({ObjectiveKind::Kill, HIDDEN + id, 1, 0, {}});
        in.quests.push_back(quest);
        in.pois.push_back({id, 0, MAP, {{900.0f, 0.0f}}, {12.0f}, 1});
    }
    in.uses.creators.push_back({VIA + Q_USED, HIDDEN + Q_USED});
    at(VIA + Q_USED, true, 1000.0f);
    in.brings.push_back(Fact(BringHow::Item, Q_CALLED));
    in.brings.back().quest = Q_CALLED;
    return in;
}

QuestObjective const& Of(QuestIndex const& index, std::uint32_t quest) { return index.Find(quest)->objectives[0]; }

QuestPlaceFixture::Found StepOf(QuestIndex const& index, std::uint32_t quest, std::uint8_t team = ALLIANCE)
{
    return QuestPlaceFixture::Nearest(*index.Find(quest), [](std::int32_t) { return true; }, MAP, 0.0f, 0.0f, team);
}

bool Brings(QuestIndex const& index, std::uint32_t quest, BringHow how, std::uint32_t via, float x)
{
    QuestObjective const& objective = Of(index, quest);
    QuestPlaceFixture::Found const step = StepOf(index, quest);
    return objective.bring.how == how && objective.bring.entries == std::vector<std::uint32_t>{via} &&
           WorkOf(objective) == Work::Bring && step.works && step.work == Work::Bring && step.place->x == x;
}

void Acts(QuestIndex const& index)
{
    Check(Brings(index, Q_KILL, BringHow::Kill, VIA + Q_KILL, 100.0f), "a kill that leaves the container");
    Check(
        Of(index, Q_KILL).seekObjects == std::vector<std::uint32_t>{HIDDEN + Q_KILL} && Of(index, Q_KILL).seek.empty(),
        "the container is what the look seeks first");
    Check(!StepOf(index, Q_KILL, HORDE).works, "no place for the side that cannot attack the creature");
    Check(Brings(index, Q_CLICK, BringHow::Object, VIA + Q_CLICK, 200.0f), "a click goes before a kill");
    Check(Of(index, Q_CLICK).seek == std::vector<std::uint32_t>{HIDDEN + Q_CLICK}, "the creature it brings is sought");
    Check(Brings(index, Q_NEAR, BringHow::Near, VIA + Q_NEAR, 3010.0f) && Of(index, Q_NEAR).areas.size() == 1,
          "only the spawn that brings this quest's creature is its place");
    Check(Brings(index, Q_TRIGGER, BringHow::Trigger, VIA + Q_TRIGGER, 400.0f) &&
              Of(index, Q_TRIGGER).areas[0].trigger == VIA + Q_TRIGGER,
          "an area trigger is its own place");
    Check(Brings(index, Q_ACCEPT, BringHow::Accept, VIA + Q_ACCEPT, 500.0f), "the giver whose accept brings it");
    Check(Brings(index, Q_ITEM, BringHow::Item, VIA + Q_ITEM, 600.0f) && Of(index, Q_ITEM).bring.reach == 0.0f,
          "an item used at the objective's point of interest");
    Check(Brings(index, Q_FOCUS, BringHow::Item, VIA + Q_FOCUS, 700.0f) && Of(index, Q_FOCUS).bring.reach == 6.0f,
          "an item used within its spell focus");
    Check(Brings(index, Q_USED, BringHow::Object, VIA + Q_USED, 1000.0f) &&
              Of(index, Q_USED).seek == std::vector<std::uint32_t>{HIDDEN + Q_USED},
          "the object whose use makes the creature to kill");
    Check(Brings(index, Q_CALLED, BringHow::Item, VIA + Q_CALLED, 900.0f), "the item that calls the creature to kill");
}

void Unchanged(QuestIndex const& index)
{
    Check(WorkOf(Of(index, Q_SPAWNED)) == Work::Loot && Of(index, Q_SPAWNED).bring.how == BringHow::None &&
              Of(index, Q_SPAWNED).seek == std::vector<std::uint32_t>{HIDDEN},
          "an item with a spawned source is looted there");
    for (std::uint32_t const id : {Q_UNKNOWN, Q_OTHER, Q_NOPLACE})
        Check(StepOf(index, id).refused && StepOf(index, id).work == Work::Item,
              "no known act, another quest's or one without a place: refused as before, quest " + std::to_string(id));
}

void Seeks(QuestIndex const& index)
{
    QuestObjective const& kill = Of(index, Q_KILL);
    QuestObjective const& click = Of(index, Q_CLICK);
    QuestObjective const& near = Of(index, Q_NEAR);
    Check(SeekCreatures(kill, Work::Bring, false).empty() &&
              SeekContainers(kill, Work::Bring, false) == std::vector<std::uint32_t>{HIDDEN + Q_KILL},
          "the first look is for the container");
    Check(SeekCreatures(kill, Work::Bring, true) == std::vector<std::uint32_t>{VIA + Q_KILL} &&
              SeekContainers(kill, Work::Bring, true).empty(),
          "the second for the creature to kill");
    Check(SeekCreatures(click, Work::Bring, false) == std::vector<std::uint32_t>{HIDDEN + Q_CLICK} &&
              SeekContainers(click, Work::Bring, true) == std::vector<std::uint32_t>{VIA + Q_CLICK} &&
              SeekCreatures(click, Work::Bring, true).empty(),
          "a click's look: the creature, then the object");
    Check(SeekCreatures(near, Work::Bring, true).empty() && SeekContainers(near, Work::Bring, true).empty(),
          "a creature that is only walked up to is never held as a foe or a container");

    std::vector<QuestFields::NeedSource> const sources =
        QuestFields::Detail::SourcesOf(index, *index.Find(Q_CLICK), 0, QuestFields::Detail::KindOf(Work::Bring));
    Check(sources.size() == 2 && sources[0].kind == FieldKind::Object && sources[0].entry == VIA + Q_CLICK &&
              sources[1].kind == FieldKind::Creature && sources[1].entry == HIDDEN + Q_CLICK,
          "the planner's need names the act's target and the source it brings");
}

void Turns()
{
    for (BringHow const how : {BringHow::Object, BringHow::Kill, BringHow::Near, BringHow::Trigger, BringHow::Accept,
                               BringHow::Item, BringHow::Buy})
    {
        std::string const name = BringHowName(how);
        bool const one = how == BringHow::Trigger || how == BringHow::Accept || how == BringHow::Item;
        Check(TurnOf(how, false, 0) == Turn::Act, name + ": the first act at once");
        Check(TurnOf(how, true, SETTLE_MS - 1) == Turn::Wait, name + ": what comes has its time");
        Check(TurnOf(how, true, SETTLE_MS) == (one ? Turn::Wait : Turn::Act), name + ": then the next target, if any");
        Check(StayMs(how) >= SETTLE_MS && StayMs(how) <= AGAIN_MS,
              name + ": the stay ends before the act is due again");
        Check(TurnOf(how, true, AGAIN_MS) == Turn::Again, name + ": nothing came: once more");
    }
    Check(!ActOver(false, false, AGAIN_MS) && ActOver(true, false, 0), "an act that a fight broke off is over at once");
    Check(!ActOver(false, true, SETTLE_MS - 1) && ActOver(false, true, SETTLE_MS),
          "an act whose source gave its item is over after the settle time");
}

// An item of each quest: 1 sold by vendors, 2 made of two parts, 3 taken out of a package the quest gives, 4 made of a
// part that nothing drops, 5 sold by a vendor and dropped by a creature
constexpr std::uint32_t PART = 2000;
constexpr std::int32_t FIRST = POI_FIRST_FETCH;
constexpr std::int32_t SECOND = POI_FIRST_FETCH + 1;

QuestIndex GotItems()
{
    QuestGather in;
    for (std::uint32_t id = 1; id <= 5; ++id)
    {
        QuestRecord quest;
        quest.id = id;
        quest.level = 20;
        quest.minLevel = 15;
        quest.xpBase = 1000;
        quest.objectives.push_back({ObjectiveKind::Item, 1000 + id, 2, POI_FIRST_ITEM, {}});
        in.quests.push_back(quest);
        in.relations.push_back({id, 90, false, false});
    }
    in.places.push_back({MAP, 1000.0f, 0.0f, 10.0f, 90, false});
    auto const vendor = [&in](std::uint32_t entry, float x, std::uint8_t hostileTo)
    {
        in.sells.push_back({1001, entry, hostileTo});
        in.targets.push_back({entry, false, MAP, x, 0.0f, 10.0f});
    };
    vendor(500, 1100.0f, 1u << HORDE);
    for (std::uint32_t i = 1; i <= 6; ++i)
        vendor(500 + i, 1100.0f + 1000.0f * i, 0);
    in.sells.push_back({1005, 501, 0});
    auto const drops = [&in](std::uint32_t item, float x)
    {
        LootRow row;
        row.lootId = row.item = item;
        row.chance = 100.0f;
        in.sources.tables[static_cast<std::size_t>(SourceKind::Corpse)].push_back(row);
        in.sources.owners.push_back({SourceKind::Corpse, item, item});
        in.sources.spawns.push_back({item, false, MAP, x, 0.0f, 10.0f});
    };
    drops(1005, 50.0f);
    drops(PART, 100.0f);
    drops(PART + 1, 900.0f);
    in.makes.push_back({2, 1002, PART, false, 0, {{FIRST, PART, 1}, {SECOND, PART + 1, 5}}});
    in.makes.push_back({3, 1003, PART + 2, true, 0, {}});
    in.makes.push_back({4, 1004, PART, false, 0, {{FIRST, PART, 1}, {SECOND, PART + 9, 1}}});
    return QuestIndex::Build(std::move(in));
}

void Items()
{
    QuestIndex const index = GotItems();
    QuestObjective const& sold = Of(index, 1);
    Check(sold.bring.how == BringHow::Buy && WorkOf(sold) == Work::Bring && sold.areas.size() == VENDORS + 1,
          "an item only vendors have is bought, at the nearest vendors for each side");
    Check(StepOf(index, 1, ALLIANCE).place->x == 1100.0f && StepOf(index, 1, HORDE).place->x == 2100.0f,
          "a vendor hostile to the side is no place for it");
    Check(QuestFields::Detail::SourcesOf(index, *index.Find(1), 0, QuestFields::NeedKind::Use).size() == VENDORS + 1,
          "the planner's need names the vendors");
    Check(Of(index, 5).bring.how == BringHow::None && WorkOf(Of(index, 5)) == Work::Loot,
          "an item with a spawned source is looted, whoever sells it");

    QuestRecord const& made = *index.Find(2);
    QuestObjective const* const one = QuestFetch::FetchOf(made, FIRST);
    QuestObjective const* const five = QuestFetch::FetchOf(made, SECOND);
    Check(Of(index, 2).bring.how == BringHow::Make && one && five && one->count == 1 && five->count == 5 &&
              five->target == PART + 1,
          "the parts of a made item are own objectives at their counts");
    auto const stepWith = [&made](bool first, bool second)
    {
        auto const log = [](std::int32_t slot) { return slot == POI_FIRST_ITEM; };
        auto const open = [&](std::int32_t slot)
        {
            return QuestFetch::IsFetch(slot) ? QuestFetch::ToFetch(made, slot, slot == FIRST ? first : second, log)
                                             : log(slot);
        };
        return QuestPlaceFixture::Nearest(made, open, MAP, 0.0f, 0.0f, ALLIANCE);
    };
    Check(stepWith(false, false).work == Work::Loot && stepWith(true, false).work == Work::Loot &&
              stepWith(true, false).place->x == 900.0f && stepWith(false, true).place->x == 100.0f,
          "each part that is missing is fetched, whichever comes first");
    Check(stepWith(true, true).work == Work::Bring, "with all parts it is made");
    QuestSlot slot;
    slot.quest = 2;
    slot.items[QUEST_ITEMS] = 1;
    slot.items[QUEST_ITEMS + 1] = 4;
    Check(QuestFields::Detail::LeftOf(*five, slot) == 1 && QuestFields::Detail::Waits(made, made.objectives[0], slot),
          "the planner counts the parts left and lets the making wait");
    slot.items[QUEST_ITEMS + 1] = 5;
    Check(!QuestFields::Detail::Waits(made, made.objectives[0], slot), "with the last part it waits no more");

    QuestObjective const& packed = Of(index, 3);
    Check(packed.bring.how == BringHow::Make && packed.bring.opens && packed.bring.parts.empty() &&
              StepOf(index, 3).place->x == 1000.0f,
          "a package the quest gives is opened where it is taken");
    Check(StepOf(index, 4).refused && index.Find(4)->objectives.size() == 1,
          "an item whose part has no place stays refused");
}
// Questing-coverage: each called quest keeps its own time and refusal
void Calls()
{
    namespace QC = Planner::QuestCalls;
    QC::Memo calls;
    std::uint32_t const at = 100000;
    QC::Note(calls, 1, at, true);
    QC::Note(calls, 2, at + 3000, true);
    Check(!QC::Due(calls, 1, at + 6000) && !QC::Due(calls, 2, at + 6000),
          "two refused calls are not due again at once");
    Check(!QC::Due(calls, 1, at + QC::AGAIN_MS - 1) && QC::Due(calls, 1, at + QC::AGAIN_MS),
          "the first is due again after 60 s");
    Check(!QC::Due(calls, 2, at + QC::AGAIN_MS + 2999) && QC::Due(calls, 2, at + QC::AGAIN_MS + 3000),
          "the second is due again after its own 60 s");
    QC::Note(calls, 3, at, false);
    QC::Note(calls, 4, at + 1000, false);
    Check(QC::Awaits(calls, 3, at + 2000) && QC::Awaits(calls, 4, at + 2000),
          "a call awaited for one quest survives the call for a second");
    Check(QC::Awaits(calls, 0, at + 2000) && !QC::Awaits(calls, 1, at + 2000),
          "any call awaited; a refused one is not");
    Check(!QC::Awaits(calls, 4, at + 1000 + QC::AGAIN_MS), "a call is awaited for 60 s");
}

// Where the item of an act at the order's place is used (q11169: an objective keeps its four largest areas, its foes
// stand at many nodes more)
void Spots()
{
    QuestObjective objective;
    objective.bring = {BringHow::Item, {ITEM_SET_DOWN}, 0.0f, true};
    objective.seek = {FOE};
    objective.areas = {{MAP, 500.0f, 0.0f, 10.0f, 5.0f, 1}};
    QuestOrderRun run;
    run.order.mapId = MAP;
    run.order.x = 450.0f;
    run.waitSpot = 3;
    run.waitX = 440.0f;
    std::optional<AreaPoint> const area = QuestFieldExec::BringSpot(objective, run, 100.0f);
    Check(area && area->x == 500.0f, "the objective's area within the node's reach");
    run.order.x = 2000.0f;
    run.waitX = 2010.0f;
    run.waitZ = 7.0f;
    std::optional<AreaPoint> const foes = QuestFieldExec::BringSpot(objective, run, 100.0f);
    Check(foes && foes->mapId == MAP && foes->x == 2010.0f && foes->z == 7.0f,
          "q11169: without one, an item set down among its foes is used at the foes' drawn place (mutant: nowhere)");
    objective.bring.first = false;
    Check(!QuestFieldExec::BringSpot(objective, run, 100.0f), "another act needs its own place");
    objective.bring.first = true;
    run.waitSpot = 0;
    Check(!QuestFieldExec::BringSpot(objective, run, 100.0f), "no place drawn: none");
}
}  // namespace

int main()
{
    Items();
    QuestIndex const index = QuestIndex::Build(Gather());
    Acts(index);
    Unchanged(index);
    Seeks(index);
    Turns();
    Calls();
    Spots();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
